/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "blurry-filter.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <memory>
#include <string>

#include <obs-frontend-api.h>

#include <QPointer>
#include <QTimer>

#include <plugin-support.h>
#include <util/platform.h>

#include "core/face-worker.h"
#include "core/lock.h"
#include "hotkeys.h"
#include "pixelate-renderer.h"
#include "ui/lock-dialog.h"

namespace {

/* Enough detail to recognise people; the detector gets a smaller copy. */
constexpr uint32_t kDetailWidth = 1280;
constexpr uint64_t kMs = 1000000ULL;
constexpr uint64_t kQueueBytes = 400ULL * 1024 * 1024; /* graphics memory for delayed frames */
constexpr uint64_t kQueueFrames = 48;
constexpr uint64_t kFreezeNs = 500 * kMs;  /* longest time a safe frame is repeated */
/* A face is covered from just before it is found, so the next camera picture must arrive
 * in time. Ten pictures a second need this much. */
constexpr int kSlowDelayMs = 200;
constexpr uint64_t kGapNs = 400 * kMs;     /* not drawn for this long: start again */

struct QueuedFrame {
	gs_texrender_t *picture = nullptr;
	uint64_t id = 0;
	uint64_t time = 0;
};

struct BlurryFilter {
	obs_source_t *context = nullptr;
	PixelateRenderer *renderer = nullptr;
	std::shared_ptr<blurry::FaceWorker> worker = std::make_shared<blurry::FaceWorker>();
	bool shader_ok = false;
	bool frame_done = false;

	/* Frames waiting for their analysis, oldest first. */
	std::deque<QueuedFrame> queue;
	std::vector<gs_texrender_t *> spare;
	uint64_t next_id = 1;
	uint32_t width = 0, height = 0;
	uint64_t last_draw = 0;   /* when the filter last ran */
	uint64_t last_shown = 0;  /* when a new safe frame was last composed */

	/* The small copy is read back one frame later so the GPU is never waited for. */
	gs_texrender_t *small_picture = nullptr;
	gs_stagesurf_t *stage[2] = {};
	QueuedFrame staged[2];
	uint32_t small_width = 0, small_height = 0;

	std::atomic<int> intensity{50};
	std::atomic<int> coverage{160};
	std::atomic<int> delay_ms{100};
	bool slow = false; /* a camera with few pictures a second */
	std::atomic<int> actual_delay_ms{0};
	std::atomic<bool> whole_frame{false};
	std::atomic<bool> only_me{true};
	std::atomic<bool> keep_area{false};
	std::atomic<bool> stalled{false};
	bool failure_logged = false;
};

BlurryFilter *self(void *data)
{
	return static_cast<BlurryFilter *>(data);
}

const char *filter_get_name(void *)
{
	return obs_module_text("Blurry");
}

const char *status_key(BlurryFilter *f)
{
	if (!f->shader_ok)
		return "Blurry.Status.ShaderError";
	if (f->worker->failed())
		return "Blurry.Status.ModelError";
	if (panic_active())
		return "Blurry.Status.Panic";
	if (f->whole_frame)
		return "Blurry.Status.WholeFrame";
	if (f->stalled)
		return "Blurry.Status.Stalled";
	const bool looking = f->worker->whole_frame();
	if (f->only_me && !everyone_active() && blurry::Lock::instance().set())
		return looking ? "Blurry.Status.LookingForMe"
			       : f->worker->me_found() ? "Blurry.Status.Locked" : "Blurry.Status.Away";
	return looking ? "Blurry.Status.Looking" : "Blurry.Status.Everyone";
}

std::string status_text(BlurryFilter *f)
{
	std::string text = obs_module_text(status_key(f));
	if (f->actual_delay_ms > 0)
		text += "\n" + std::string(obs_module_text("Blurry.Delay.Now")) + " " + std::to_string(f->actual_delay_ms) + " ms";
	return text;
}

/* Used by the tests. A fault can only ever hide more of the picture. */
void proc_status(void *data, calldata_t *cd)
{
	BlurryFilter *f = self(data);
	calldata_set_string(cd, "status", status_key(f));
	calldata_set_bool(cd, "panic", panic_active());
	calldata_set_float(cd, "detect_ms", f->worker->last_ms());
	calldata_set_int(cd, "delay_ms", f->actual_delay_ms);
	calldata_set_int(cd, "queued", (long long)f->queue.size());
}

void proc_fault(void *data, calldata_t *cd)
{
	self(data)->worker->fault = (int)calldata_int(cd, "kind");
}

void filter_update(void *data, obs_data_t *settings)
{
	BlurryFilter *f = self(data);
	f->intensity = (int)obs_data_get_int(settings, "intensity");
	f->coverage = std::clamp((int)obs_data_get_int(settings, "coverage"), 100, 250);
	f->delay_ms = std::clamp((int)obs_data_get_int(settings, "delay"), 50, 300);
	const char *mode = obs_data_get_string(settings, "mode");
	f->whole_frame = strcmp(mode, "whole") == 0;
	f->only_me = strcmp(mode, "me") == 0;
	f->keep_area = strcmp(obs_data_get_string(settings, "lost"), "area") == 0;
}

void filter_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "mode", "me");
	obs_data_set_default_string(settings, "lost", "whole");
	obs_data_set_default_int(settings, "intensity", 50);
	obs_data_set_default_int(settings, "coverage", 160);
	obs_data_set_default_int(settings, "delay", 100);
}

void *filter_create(obs_data_t *settings, obs_source_t *context)
{
	auto *f = new BlurryFilter;
	f->context = context;
	f->renderer = new PixelateRenderer;

	char *shader = obs_module_file("pixelate.effect");
	char *model = obs_module_file("models/face_detection_yunet_2023mar.onnx");
	char *people = obs_module_file("models/face_recognition_sface_2021dec.onnx");
	obs_enter_graphics();
	f->shader_ok = f->renderer->load(shader);
	f->small_picture = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	obs_leave_graphics();
	f->worker->start(model ? model : "", people ? people : "");
	bfree(shader);
	bfree(model);
	bfree(people);

	proc_handler_t *ph = obs_source_get_proc_handler(context);
	proc_handler_add(ph,
			 "void blurry_status(out string status, out bool panic, out float detect_ms, "
			 "out int delay_ms, out int queued)",
			 proc_status, f);
	proc_handler_add(ph, "void blurry_fault(in int kind)", proc_fault, f);
	filter_update(f, settings);
	return f;
}

/* Drops every waiting frame. Nothing is shown until a new frame has been analysed. */
void start_again(BlurryFilter *f)
{
	for (QueuedFrame &q : f->queue)
		f->spare.push_back(q.picture);
	f->queue.clear();
	f->staged[0] = f->staged[1] = QueuedFrame();
	f->renderer->reset();
	f->worker->reset();
	f->last_shown = 0;
}

void free_pictures(BlurryFilter *f)
{
	for (gs_texrender_t *t : f->spare)
		gs_texrender_destroy(t);
	f->spare.clear();
	for (gs_stagesurf_t *&s : f->stage) {
		gs_stagesurface_destroy(s);
		s = nullptr;
	}
}

void filter_destroy(void *data)
{
	BlurryFilter *f = self(data);
	obs_enter_graphics();
	start_again(f);
	free_pictures(f);
	gs_texrender_destroy(f->small_picture);
	delete f->renderer;
	obs_leave_graphics();
	delete f;
}

bool open_lock_dialog(obs_properties_t *, obs_property_t *, void *data)
{
	static QPointer<LockDialog> open;
	if (open) {
		open->raise();
		open->activateWindow();
		return false;
	}
	BlurryFilter *f = self(data);
	obs_weak_source_t *weak = obs_source_get_weak_source(f->context);
	std::shared_ptr<obs_weak_source_t> filter(weak, obs_weak_source_release);
	open = new LockDialog(
		f->worker, [](const char *key) { return QString::fromUtf8(obs_module_text(key)); },
		[filter] {
			obs_log(LOG_INFO, "locked onto a face");
			if (obs_source_t *source = obs_weak_source_get_source(filter.get())) {
				obs_data_t *settings = obs_data_create();
				obs_data_set_string(settings, "mode", "me");
				obs_source_update(source, settings);
				obs_source_update_properties(source);
				obs_data_release(settings);
				obs_source_release(source);
			}
			/* Recognising the person takes a moment longer; then the status is right. */
			QObject *window = static_cast<QObject *>(obs_frontend_get_main_window());
			if (!window)
				return;
			QTimer::singleShot(2000, window, [filter] {
				if (obs_source_t *source = obs_weak_source_get_source(filter.get())) {
					obs_source_update_properties(source);
					obs_source_release(source);
				}
			});
		},
		static_cast<QWidget *>(obs_frontend_get_main_window()));
	open->show();
	return false;
}

obs_properties_t *filter_get_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	if (data) {
		obs_properties_add_text(props, "status", status_text(self(data)).c_str(), OBS_TEXT_INFO);
		obs_properties_add_button(props, "refresh", obs_module_text("Blurry.Refresh"),
					  [](obs_properties_t *all, obs_property_t *, void *d) {
						  obs_property_set_description(obs_properties_get(all, "status"),
									       status_text(self(d)).c_str());
						  return true;
					  });
	}
	obs_property_t *mode = obs_properties_add_list(props, "mode", obs_module_text("Blurry.Mode"),
						       OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(mode, obs_module_text("Blurry.Mode.Me"), "me");
	obs_property_list_add_string(mode, obs_module_text("Blurry.Mode.Everyone"), "everyone");
	obs_property_list_add_string(mode, obs_module_text("Blurry.Mode.Whole"), "whole");

	obs_properties_add_button(props, "lock", obs_module_text("Blurry.Lock"), open_lock_dialog);
	obs_property_t *forget = obs_properties_add_button(props, "forget", obs_module_text("Blurry.Forget"),
							   [](obs_properties_t *, obs_property_t *button, void *) {
								   blurry::Lock::instance().forget();
								   obs_log(LOG_INFO, "forgot the locked face");
								   obs_property_set_visible(button, false);
								   return true;
							   });
	obs_property_set_visible(forget, blurry::Lock::instance().set());
	obs_property_t *lost = obs_properties_add_list(props, "lost", obs_module_text("Blurry.Lost"), OBS_COMBO_TYPE_LIST,
						       OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(lost, obs_module_text("Blurry.Lost.Whole"), "whole");
	obs_property_list_add_string(lost, obs_module_text("Blurry.Lost.Area"), "area");

	obs_property_t *p = obs_properties_add_int_slider(props, "intensity", obs_module_text("Blurry.Intensity"), 1,
							  100, 1);
	obs_property_set_long_description(p, obs_module_text("Blurry.Intensity.Hint"));
	obs_properties_add_text(props, "low_warning", obs_module_text("Blurry.Intensity.Low"), OBS_TEXT_INFO);
	obs_property_set_modified_callback(p, [](obs_properties_t *all, obs_property_t *, obs_data_t *settings) {
		obs_property_t *warning = obs_properties_get(all, "low_warning");
		const bool show = obs_data_get_int(settings, "intensity") < 30;
		const bool changed = obs_property_visible(warning) != show;
		obs_property_set_visible(warning, show);
		return changed;
	});
	p = obs_properties_add_int_slider(props, "coverage", obs_module_text("Blurry.Coverage"), 100, 250, 5);
	obs_property_int_set_suffix(p, "%");
	obs_property_set_long_description(p, obs_module_text("Blurry.Coverage.Hint"));
	p = obs_properties_add_int_slider(props, "delay", obs_module_text("Blurry.Delay"), 50, 300, 10);
	obs_property_int_set_suffix(p, " ms");
	obs_property_set_long_description(p, obs_module_text("Blurry.Delay.Hint"));
	obs_properties_add_text(props, "sync", obs_module_text("Blurry.Delay.Sync"), OBS_TEXT_INFO);
	obs_properties_add_text(props, "limits", obs_module_text("Blurry.Limits"), OBS_TEXT_INFO);
	return props;
}

void filter_tick(void *data, float)
{
	BlurryFilter *f = self(data);
	f->frame_done = false;
	f->worker->set_rules({f->only_me && !everyone_active(), f->keep_area});
	if (f->worker->failed() && !f->failure_logged) {
		f->failure_logged = true;
		obs_log(LOG_ERROR, "%s; the whole camera will be pixelated", f->worker->error_text().c_str());
	}
}

bool capture_camera(BlurryFilter *f, gs_texrender_t *picture, uint32_t width, uint32_t height)
{
	obs_source_t *target = obs_filter_get_target(f->context);
	obs_source_t *parent = obs_filter_get_parent(f->context);

	gs_texrender_reset(picture);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	const bool begun = gs_texrender_begin_with_color_space(picture, width, height, GS_CS_SRGB);
	if (begun) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)width, 0.0f, (float)height, -100.0f, 100.0f);
		const uint32_t flags = obs_source_get_output_flags(target);
		if (target == parent && !(flags & (OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_ASYNC)))
			obs_source_default_render(target);
		else
			obs_source_video_render(target);
		gs_texrender_end(picture);
	}
	gs_blend_state_pop();
	return begun;
}

/* Sends the previous small copy to the worker, then starts reading the new one. */
void analyse(BlurryFilter *f, const QueuedFrame &frame)
{
	if (f->staged[0].id && f->stage[0]) {
		uint8_t *data;
		uint32_t linesize;
		if (gs_stagesurface_map(f->stage[0], &data, &linesize)) {
			blurry::SmallImage image;
			image.width = (int)f->small_width;
			image.height = (int)f->small_height;
			image.scale = (float)f->width / f->small_width;
			image.bgra = f->worker->buffer((size_t)f->small_width * f->small_height * 4);
			for (uint32_t y = 0; y < f->small_height; y++)
				memcpy(&image.bgra[(size_t)y * f->small_width * 4], data + (size_t)y * linesize,
				       (size_t)f->small_width * 4);
			gs_stagesurface_unmap(f->stage[0]);
			f->worker->submit(f->staged[0].id, f->staged[0].time / 1e9, (int)f->width, (int)f->height,
					 std::move(image));
		}
		f->staged[0] = QueuedFrame();
	}
	std::swap(f->stage[0], f->stage[1]);
	std::swap(f->staged[0], f->staged[1]);

	if (!f->stage[0])
		f->stage[0] = gs_stagesurface_create(f->small_width, f->small_height, GS_BGRA);
	if (f->renderer->shrink(f->small_picture, gs_texrender_get_texture(frame.picture), f->small_width,
				f->small_height)) {
		gs_stage_texture(f->stage[0], gs_texrender_get_texture(f->small_picture));
		f->staged[0] = frame;
	}
}

void process_frame(BlurryFilter *f)
{
	obs_source_t *target = obs_filter_get_target(f->context);
	const uint32_t width = target ? obs_source_get_base_width(target) : 0;
	const uint32_t height = target ? obs_source_get_base_height(target) : 0;
	const uint64_t now = os_gettime_ns();

	if (!f->shader_ok || !width || !height || !obs_filter_get_parent(f->context)) {
		start_again(f);
		return;
	}
	if (width != f->width || height != f->height || now - f->last_draw > kGapNs) {
		start_again(f);
		if (width != f->width || height != f->height)
			free_pictures(f);
		f->width = width;
		f->height = height;
		f->small_width = std::min(width, kDetailWidth);
		f->small_height = std::max(1u, (uint32_t)((uint64_t)height * f->small_width / width));
	}
	f->last_draw = now;
	if (!f->last_shown)
		f->last_shown = now;

	/* Take the new camera frame into the queue. */
	const size_t most = (size_t)std::clamp<uint64_t>(kQueueBytes / ((uint64_t)width * height * 4), 4, kQueueFrames);
	if (f->queue.size() >= most) {
		f->spare.push_back(f->queue.front().picture);
		f->queue.pop_front();
	}
	QueuedFrame frame;
	if (f->spare.empty()) {
		frame.picture = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	} else {
		frame.picture = f->spare.back();
		f->spare.pop_back();
	}
	frame.id = f->next_id++;
	frame.time = now;
	if (frame.picture && capture_camera(f, frame.picture, width, height)) {
		f->queue.push_back(frame);
		analyse(f, frame);
	} else {
		f->spare.push_back(frame.picture);
	}

	/* Show the newest frame that is old enough. When the queue is full, the oldest
	 * frame is due now, which shortens the delay at 4K. */
	const float pace = f->worker->camera_pace();
	f->slow = width < (uint32_t)blurry::kTinyWidth || pace > (f->slow ? 0.055f : 0.075f);
	const uint64_t delay = (f->slow ? std::max(f->delay_ms.load(), kSlowDelayMs) : f->delay_ms.load()) * kMs;
	size_t due = 0;
	while (due < f->queue.size() && now - f->queue[due].time >= delay)
		due++;
	if (!due && f->queue.size() >= most)
		due = 1;
	const int intensity = f->intensity;
	const bool hide_all = f->whole_frame || panic_active();
	while (due > 0) {
		QueuedFrame &q = f->queue[due - 1];
		blurry::Plan plan;
		const bool known = f->worker->plan(q.id, f->coverage / 100.0f, intensity, plan);
		const bool too_long = now - f->last_shown > kFreezeNs;
		if (!known && !hide_all && !too_long) {
			due--; /* try an older frame before repeating the last one */
			continue;
		}
		plan.whole_frame = plan.whole_frame || hide_all || !known;
		if (f->renderer->compose(gs_texrender_get_texture(q.picture), width, height, plan, intensity)) {
			if (known || hide_all)
				f->last_shown = now;
			f->stalled = !known;
			f->actual_delay_ms = (int)((now - q.time) / kMs);
		}
		for (size_t i = 0; i < due; i++) {
			f->spare.push_back(f->queue.front().picture);
			f->queue.pop_front();
		}
		break;
	}
}

/* Never call obs_source_skip_video_filter() here: it shows the raw camera. When
 * anything goes wrong, draw nothing (PRD section 4). */
void filter_video_render(void *data, gs_effect_t *)
{
	BlurryFilter *f = self(data);

	/* OBS can draw a filter several times per frame; do the work once. */
	if (!f->frame_done) {
		f->frame_done = true;
		process_frame(f);
	}

	gs_texture_t *tex = f->renderer->texture();
	if (!tex)
		return;
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), tex);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(tex, 0, f->renderer->width(), f->renderer->height());
	gs_enable_framebuffer_srgb(srgb);
}

/* Everything is composed in SRGB, and OBS converts from there. */
enum gs_color_space filter_color_space(void *, size_t, const enum gs_color_space *)
{
	return GS_CS_SRGB;
}

struct obs_source_info make_filter_info()
{
	struct obs_source_info info = {};
	info.id = "blurry_filter";
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB;
	info.get_name = filter_get_name;
	info.create = filter_create;
	info.destroy = filter_destroy;
	info.update = filter_update;
	info.get_defaults = filter_defaults;
	info.get_properties = filter_get_properties;
	info.video_tick = filter_tick;
	info.video_render = filter_video_render;
	info.video_get_color_space = filter_color_space;
	return info;
}

} // namespace

struct obs_source_info blurry_filter_info = make_filter_info();
