/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

/* Loads the built plugin into the installed OBS libraries and checks what the
 * filter outputs, pixel by pixel. Run it through tests/run-smoke.ps1. */
#include <obs.h>
#include <util/platform.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include "core/face-recognizer.h"
#include "core/lock.h"
#include "core/regions.h"
#include "obs/pixelate-renderer.h"

static int failures = 0;

static void check(bool ok, const std::string &what)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
	if (!ok)
		failures++;
}

struct Image {
	int w = 0, h = 0;
	std::vector<uint8_t> px; /* BGRA */
	const uint8_t *at(int x, int y) const { return &px[((size_t)y * w + x) * 4]; }
};

/* Per-pixel noise: any unpixelated part of the output is easy to spot. */
static Image noise(int w, int h)
{
	Image im{w, h, std::vector<uint8_t>((size_t)w * h * 4)};
	uint32_t s = 12345;
	for (size_t i = 0; i < im.px.size(); i += 4) {
		s = s * 1664525u + 1013904223u;
		im.px[i] = s >> 24;
		im.px[i + 1] = s >> 16;
		im.px[i + 2] = s >> 8;
		im.px[i + 3] = 255;
	}
	return im;
}

static Image read_back(gs_texrender_t *tr, int w, int h)
{
	Image out;
	gs_stagesurf_t *stage = gs_stagesurface_create(w, h, GS_BGRA);
	gs_stage_texture(stage, gs_texrender_get_texture(tr));
	uint8_t *data;
	uint32_t linesize;
	if (gs_stagesurface_map(stage, &data, &linesize)) {
		out = {w, h, std::vector<uint8_t>((size_t)w * h * 4)};
		for (int y = 0; y < h; y++)
			memcpy(&out.px[(size_t)y * w * 4], data + (size_t)y * linesize, (size_t)w * 4);
		gs_stagesurface_unmap(stage);
	}
	gs_stagesurface_destroy(stage);
	return out;
}

template<typename Draw> static Image render(int w, int h, Draw draw)
{
	Image out;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	if (gs_texrender_begin(tr, w, h)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		draw();
		gs_texrender_end(tr);
		out = read_back(tr, w, h);
	}
	gs_blend_state_pop();
	gs_texrender_destroy(tr);
	obs_leave_graphics();
	return out;
}

static bool blank(const Image &im)
{
	return !im.px.empty() && std::all_of(im.px.begin(), im.px.end(), [](uint8_t v) { return v == 0; });
}

/* True if every block in the region is one flat colour near the camera's average. */
static bool is_mosaic(const Image &out, const Image &in, const blurry::Region &r, bool flat_only = false)
{
	const float bw = r.area.w / r.cols, bh = r.area.h / r.rows;
	for (int by = 0; by < r.rows; by++) {
		for (int bx = 0; bx < r.cols; bx++) {
			const int x0 = std::max(0, (int)std::lround(r.area.x + bx * bw));
			const int y0 = std::max(0, (int)std::lround(r.area.y + by * bh));
			const int x1 = std::min(out.w, (int)std::lround(r.area.x + (bx + 1) * bw));
			const int y1 = std::min(out.h, (int)std::lround(r.area.y + (by + 1) * bh));
			if (x0 >= x1 || y0 >= y1)
				continue;
			double sum[3] = {};
			for (int y = y0; y < y1; y++)
				for (int x = x0; x < x1; x++)
					for (int c = 0; c < 3; c++) {
						if (std::abs(out.at(x, y)[c] - out.at(x0, y0)[c]) > 1) {
							if (!flat_only)
								printf("      block %d,%d is not flat: %d vs %d\n", bx, by,
								       out.at(x, y)[c], out.at(x0, y0)[c]);
							return false;
						}
						if (!flat_only)
							sum[c] += in.at(x, y)[c];
					}
			const double n = (double)(x1 - x0) * (y1 - y0);
			for (int c = 0; c < 3 && n >= 256 && !flat_only; c++)
				if (std::fabs(sum[c] / n - out.at(x0, y0)[c]) > 40) {
					printf("      block %d,%d is flat but %d, camera average %.0f\n", bx, by,
					       out.at(x0, y0)[c], sum[c] / n);
					return false;
				}
		}
	}
	return true;
}

/* OBS can supply an empty picture for a moment after a camera changes size. */
static bool black(const Image &im)
{
	for (size_t i = 0; i < im.px.size(); i += 4)
		if (im.px[i] || im.px[i + 1] || im.px[i + 2])
			return false;
	return true;
}

/* A frame still at the old size fills only part of the picture; the rest is empty. */
static bool is_old_mosaic(const Image &out, int old_w, int old_h)
{
	const int w = std::min(out.w, old_w), h = std::min(out.h, old_h);
	Image part{w, h, std::vector<uint8_t>((size_t)w * h * 4)};
	for (int y = 0; y < out.h; y++)
		for (int x = 0; x < out.w; x++) {
			if (x < w && y < h)
				memcpy(&part.px[((size_t)y * w + x) * 4], out.at(x, y), 4);
			else if (out.at(x, y)[0] || out.at(x, y)[1] || out.at(x, y)[2])
				return false;
		}
	return is_mosaic(part, part, blurry::whole_frame_region(old_w, old_h, 50), true);
}

/* Webcams are async sources, so the test camera is one too. */
static void register_camera()
{
	struct obs_source_info info = {};
	info.id = "test_camera";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO;
	info.get_name = [](void *) { return "camera"; };
	info.create = [](obs_data_t *, obs_source_t *s) -> void * { return s; };
	info.destroy = [](void *) {};
	obs_register_source(&info);
}

/* Draws the camera every time OBS draws its scene, as a real scene would. Drawing at any
 * other moment makes OBS throw most camera frames away. */
static struct Screen {
	std::mutex mutex;
	std::condition_variable done;
	obs_source_t *camera = nullptr;
	int w = 0, h = 0;
	gs_texrender_t *picture = nullptr;
	bool wanted = false;
	Image image;

	static void draw(void *data, uint32_t, uint32_t)
	{
		auto *s = static_cast<Screen *>(data);
		std::lock_guard<std::mutex> hold(s->mutex);
		if (!s->camera)
			return;
		if (!s->picture)
			s->picture = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
		gs_texrender_reset(s->picture);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		if (gs_texrender_begin(s->picture, s->w, s->h)) {
			struct vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)s->w, 0.0f, (float)s->h, -100.0f, 100.0f);
			obs_source_video_render(s->camera);
			gs_texrender_end(s->picture);
			if (s->wanted) {
				s->image = read_back(s->picture, s->w, s->h);
				s->wanted = false;
				s->done.notify_all();
			}
		}
		gs_blend_state_pop();
	}
	Image next(obs_source_t *source, int width, int height)
	{
		std::unique_lock<std::mutex> hold(mutex);
		camera = source;
		w = width;
		h = height;
		wanted = true;
		done.wait(hold, [&] { return !wanted; });
		return std::move(image);
	}
	void off()
	{
		std::lock_guard<std::mutex> hold(mutex);
		camera = nullptr;
	}
	void close()
	{
		obs_remove_main_render_callback(draw, this);
		obs_enter_graphics();
		gs_texrender_destroy(picture);
		obs_leave_graphics();
	}
} screen;

/* One camera frame arrives, 30 times a second, and the next picture OBS draws is returned. */
static Image step(obs_source_t *camera, const Image &im, int out_w, int out_h)
{
	struct obs_source_frame f = {};
	f.data[0] = const_cast<uint8_t *>(im.px.data());
	f.linesize[0] = im.w * 4;
	f.width = im.w;
	f.height = im.h;
	f.format = VIDEO_FORMAT_BGRA;
	f.full_range = true;
	static uint64_t next = 0;
	const uint64_t now = os_gettime_ns();
	if (next > now)
		os_sleepto_ns(next);
	next = std::max(next, now) + 33333333;
	f.timestamp = os_gettime_ns();
	obs_source_output_video(camera, &f);
	return screen.next(camera, out_w, out_h);
}

static Image steps(obs_source_t *camera, const Image &im, int count)
{
	Image out;
	for (int i = 0; i < count; i++)
		out = step(camera, im, im.w, im.h);
	return out;
}

struct Status {
	std::string key;
	bool panic = false;
	double detect_ms = 0;
	int delay_ms = 0;
};

static Status status(obs_source_t *filter)
{
	calldata_t cd = {};
	proc_handler_call(obs_source_get_proc_handler(filter), "blurry_status", &cd);
	const char *key = calldata_string(&cd, "status");
	Status s{key ? key : "", calldata_bool(&cd, "panic"), calldata_float(&cd, "detect_ms"),
		 (int)calldata_int(&cd, "delay_ms")};
	calldata_free(&cd);
	return s;
}

static void set(obs_source_t *filter, const char *mode, int intensity)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "mode", mode);
	obs_data_set_int(d, "intensity", intensity);
	obs_source_update(filter, d);
	obs_data_release(d);
}

static void fault(obs_source_t *filter, int kind)
{
	calldata_t cd = {};
	calldata_set_int(&cd, "kind", kind);
	proc_handler_call(obs_source_get_proc_handler(filter), "blurry_fault", &cd);
	calldata_free(&cd);
}

static obs_hotkey_id find_hotkey(const char *name)
{
	std::pair<const char *, obs_hotkey_id> look{name, OBS_INVALID_HOTKEY_ID};
	obs_enum_hotkeys(
		[](void *data, obs_hotkey_id found, obs_hotkey_t *key) {
			auto *l = static_cast<std::pair<const char *, obs_hotkey_id> *>(data);
			if (strcmp(obs_hotkey_get_name(key), l->first) == 0)
				l->second = found;
			return true;
		},
		&look);
	return look.second;
}

static obs_hotkey_id panic_hotkey()
{
	return find_hotkey("Blurry.Panic");
}

static void press(const char *name)
{
	const obs_hotkey_id id = find_hotkey(name);
	obs_hotkey_enable_callback_rerouting(true); /* the OBS app does this at startup */
	obs_hotkey_trigger_routed_callback(id, true);
	obs_hotkey_trigger_routed_callback(id, false);
}

static void press_panic()
{
	press("Blurry.Panic");
}

struct Rig {
	obs_source_t *camera, *filter;
	Rig()
	{
		camera = obs_source_create_private("test_camera", "camera", nullptr);
		filter = obs_source_create("blurry_filter", "blurry", nullptr, nullptr);
		obs_source_inc_showing(camera);
		obs_source_filter_add(camera, filter);
	}
	~Rig()
	{
		screen.off();
		obs_source_filter_remove(camera, filter);
		obs_source_dec_showing(camera);
		obs_source_release(filter);
		obs_source_release(camera);
	}
};

/* What must be on screen when faces cannot be found. */
enum class Expect { kBlank, kWholeFrame };

static void test_sizes(Expect expect, const char *mode)
{
	static const int sizes[][2] = {{160, 120}, {320, 240}, {640, 480}, {1280, 720}, {1920, 1080}, {3840, 2160}, {1280, 720}};
	{
		obs_source_t *camera = obs_source_create_private("test_camera", "camera", nullptr);
		obs_source_inc_showing(camera);
		const Image in = noise(640, 480);
		check(steps(camera, in, 6).px == in.px, "camera is visible without the filter");
		screen.off();
		obs_source_dec_showing(camera);
		obs_source_release(camera);
	}

	/* One running camera, so each step is also a live resolution change. */
	Rig rig;
	int old_w = 0, old_h = 0;
	for (auto &size : sizes) {
		const int w = size[0], h = size[1];
		const std::string at = std::to_string(w) + "x" + std::to_string(h);
		const Image in = noise(w, h);
		set(rig.filter, mode, 50);

		bool covered = true, arrived = false;
		int shown = 0;
		for (int i = 0; i < 40 && shown < 4; i++) {
			const Image out = step(rig.camera, in, w, h);
			arrived = (int)obs_source_get_base_width(rig.camera) == w;
			const bool now = !black(out) && is_mosaic(out, in, blurry::whole_frame_region(w, h, 50), true);
			covered = covered && (black(out) || now || (old_w && is_old_mosaic(out, old_w, old_h)));
			shown += arrived && (expect == Expect::kBlank ? i > 10 : now);
		}
		check(arrived && shown >= 4, at + ": camera switched to this size");
		check(covered, at + ": nothing exposed while switching");
		old_w = w;
		old_h = h;
		if (expect == Expect::kBlank) {
			check(blank(steps(rig.camera, in, 6)), at + ": nothing is shown");
			continue;
		}
		for (int intensity : {1, 50, 99, 100}) {
			set(rig.filter, mode, intensity);
			Image out = steps(rig.camera, in, 8);
			/* Checking a 4K frame can take long enough for the filter to start again. */
			for (int i = 0; i < 30 && black(out); i++)
				out = steps(rig.camera, in, 4);
			check(is_mosaic(out, in, blurry::whole_frame_region(w, h, intensity)),
			      at + ": whole frame pixelated at intensity " + std::to_string(intensity));
		}
	}
}

static void test_panic()
{
	Rig rig;
	check(!status(rig.filter).panic, "panic starts off");
	/* Studio Mode puts a separate copy of the filter on air. */
	obs_source_t *copy = obs_source_duplicate(rig.filter, "on-air copy", true);
	press_panic();
	check(status(rig.filter).panic, "panic hotkey turns panic on");
	check(copy && status(copy).panic, "panic also reaches the on-air copy");
	press_panic();
	check(!status(rig.filter).panic && !status(copy).panic, "panic hotkey turns panic off");
	obs_source_release(copy);
	obs_key_combination_t key = {INTERACT_CONTROL_KEY, OBS_KEY_F9};
	obs_hotkey_load_bindings(panic_hotkey(), &key, 1);
}

/* A portrait moving about in front of a textured wall. */
class Room {
public:
	Room(const std::string &portrait, int w, int h) : wall(noise(w, h))
	{
		for (size_t i = 0; i < wall.px.size(); i++)
			if (i % 4 != 3)
				wall.px[i] = (uint8_t)(110 + wall.px[i] / 8);
		cv::Mat p = cv::imread(portrait, cv::IMREAD_COLOR), big;
		k = h * 0.8f / p.rows;
		cv::resize(p, big, cv::Size(), k, k, k < 1 ? cv::INTER_AREA : cv::INTER_LINEAR);
		person = {big.cols, big.rows, std::vector<uint8_t>((size_t)big.cols * big.rows * 4)};
		const Image grain = noise(big.cols, big.rows);
		for (int i = 0; i < big.cols * big.rows; i++) {
			for (int c = 0; c < 3; c++)
				person.px[i * 4 + c] = (uint8_t)std::clamp(
					big.ptr<uint8_t>()[i * 3 + c] + (grain.px[i * 4 + c] / 5 - 25), 0, 255);
			person.px[i * 4 + 3] = 255;
		}
	}
	/* x is the left edge of the portrait, as a share of the free width. */
	Image frame(float x, blurry::Rect &face) const
	{
		Image im = wall;
		const int px = (int)(x * (im.w - person.w)), py = im.h - person.h;
		for (int y = 0; y < person.h; y++)
			memcpy(&im.px[((size_t)(y + py) * im.w + px) * 4], &person.px[(size_t)y * person.w * 4],
			       (size_t)person.w * 4);
		face = {px + 178 * k, py + 63 * k, 90 * k, 113 * k};
		return im;
	}
	Image empty() const { return wall; }

private:
	Image wall, person;
	float k = 1;
};

struct Shot {
	Image im;
	blurry::Rect face;
};

/* The largest share of the face that matches any recent camera frame. */
static float bare_share(const Image &out, const std::deque<Shot> &recent)
{
	float worst = 0;
	const int stride = std::max(1, out.h / 360);
	for (const Shot &s : recent) {
		int seen = 0, bare = 0;
		for (float y = s.face.y; y < s.face.y + s.face.h; y += stride)
			for (float x = s.face.x; x < s.face.x + s.face.w; x += stride) {
				const float ex = (x - s.face.x) / s.face.w * 2 - 1, ey = (y - s.face.y) / s.face.h * 2 - 1;
				if (ex * ex + ey * ey > 1)
					continue;
				const uint8_t *a = out.at((int)x, (int)y), *b = s.im.at((int)x, (int)y);
				seen++;
				bare += std::abs(a[0] - b[0]) <= 2 && std::abs(a[1] - b[1]) <= 2 && std::abs(a[2] - b[2]) <= 2;
			}
		worst = std::max(worst, seen ? (float)bare / seen : 0);
	}
	return worst;
}

static bool wall_visible(const Image &out, const Image &wall)
{
	int same = 0;
	for (int x = 0; x < 50; x++)
		same += memcmp(out.at(x, 5), wall.at(x, 5), 3) == 0;
	return same > 45;
}

static void save_bmp(const std::string &path, const Image &im)
{
	const uint32_t size = 54 + (uint32_t)im.px.size();
	uint8_t head[54] = {'B', 'M'};
	const int32_t w = im.w, h = -im.h;
	const uint32_t offset = 54, info = 40;
	const uint16_t planes = 1, bits = 32;
	memcpy(head + 2, &size, 4);
	memcpy(head + 10, &offset, 4);
	memcpy(head + 14, &info, 4);
	memcpy(head + 18, &w, 4);
	memcpy(head + 22, &h, 4);
	memcpy(head + 26, &planes, 2);
	memcpy(head + 28, &bits, 2);
	if (FILE *f = os_fopen(path.c_str(), "wb")) {
		fwrite(head, 1, sizeof(head), f);
		fwrite(im.px.data(), 1, im.px.size(), f);
		fclose(f);
	}
}

static void test_face(const std::string &portrait, int w, int h)
{
	const std::string at = std::to_string(w) + "x" + std::to_string(h);
	Rig rig;
	const Room room(portrait, w, h);
	const Image wall = room.empty();
	std::deque<Shot> recent;
	float worst = 0;
	int frames = 0, clear = 0, exposed = 0;
	double detect = 0;
	Image last;
	auto act = [&](float x) {
		Shot s;
		if (w < blurry::kTinyWidth && frames % 3) /* a tiny camera sends ten pictures a second */
			s = recent.back();
		else
			s.im = room.frame(x, s.face);
		recent.push_back(s);
		if (recent.size() > 16)
			recent.pop_front();
		const Image out = step(rig.camera, recent.back().im, w, h);
		const float bare = blank(out) ? 0 : bare_share(out, recent);
		worst = std::max(worst, bare);
		exposed += bare > 0.03f;
		frames++;
		clear += !blank(out) && wall_visible(out, wall);
		last = out;
		return out;
	};
	const auto whole = [&](const Image &out) {
		return !blank(out) && is_mosaic(out, out, blurry::whole_frame_region(w, h, 50), true);
	};

	for (int i = 0; i < 90; i++) {
		act(0.5f + 0.35f * std::sin(i * 0.12f));
		detect = std::max(detect, status(rig.filter).detect_ms);
		if (i == 60 && getenv("BLURRY_SAVE"))
			save_bmp(getenv("BLURRY_SAVE") + ("/face-" + at + ".bmp"), last);
	}
	printf("      %s: %d frames, %d with a clear background, worst face match %.1f%%, detection up to %.0f ms, delay %d ms\n",
	       at.c_str(), frames, clear, worst * 100, detect, status(rig.filter).delay_ms);
	check(exposed == 0, at + ": moving face is never exposed");
	check(clear > 50, at + ": only the face is pixelated, not the whole picture");
	check(status(rig.filter).key == "Blurry.Status.Everyone", at + ": status says it is working");

	exposed = 0;
	fault(rig.filter, 1);
	Image out;
	const uint64_t stalled = os_gettime_ns(); /* by the clock: 4K test frames are slow to make */
	while (os_gettime_ns() - stalled < 350000000ULL)
		out = act(0.5f);
	check(!whole(out), at + ": when detection stalls, the last safe frame is repeated first");
	for (int i = 0; i < 14; i++)
		out = act(0.1f + 0.05f * i);
	check(whole(out), at + ": after 500 ms the whole frame is pixelated");
	fault(rig.filter, 0);
	for (int i = 0; i < 15; i++)
		out = act(0.5f);
	check(!whole(out) && !blank(out), at + ": it recovers when detection does");
	fault(rig.filter, 2);
	for (int i = 0; i < 10; i++)
		out = act(0.5f);
	check(whole(out), at + ": when detection fails, the whole frame is pixelated");
	fault(rig.filter, 0);
	for (int i = 0; i < 15; i++)
		act(0.5f);
	press_panic();
	for (int i = 0; i < 3; i++)
		out = act(0.5f);
	check(whole(out), at + ": panic pixelates the whole frame");
	press_panic();
	for (int i = 0; i < 10; i++)
		act(0.5f);
	screen.off();
	os_sleep_ms(600); /* the scene is switched away and back */
	out = act(0.9f);
	check(blank(out), at + ": nothing old is shown after switching back");
	for (int i = 0; i < 10; i++)
		act(0.9f);
	check(exposed == 0, at + ": face is never exposed during any of these faults");
}

/* A person cut out of a portrait, with grain so that any clear part can be recognised. */
struct Person {
	Image im;
	blurry::Rect face;
	Person(blurry::FaceDetector &detector, const std::string &path, float face_height)
	{
		cv::Mat p = cv::imread(path, cv::IMREAD_COLOR), bgra, big;
		if (p.cols > 640)
			cv::resize(p, p, cv::Size(640, p.rows * 640 / p.cols), 0, 0, cv::INTER_AREA);
		cv::cvtColor(p, bgra, cv::COLOR_BGR2BGRA);
		blurry::SmallImage s;
		s.width = p.cols;
		s.height = p.rows;
		s.bgra.assign(bgra.data, bgra.data + bgra.total() * 4);
		blurry::Detection best;
		for (const auto &d : detector.detect(s))
			if (d.box.w * d.score > best.box.w * best.score)
				best = d;
		const blurry::Rect &f = best.box;
		const cv::Rect cut = cv::Rect((int)(f.x - f.w * 0.6f), (int)(f.y - f.h * 0.5f), (int)(f.w * 2.2f), (int)(f.h * 2)) &
				     cv::Rect(0, 0, p.cols, p.rows);
		const float k = face_height / f.h;
		cv::resize(bgra(cut), big, cv::Size(), k, k, k < 1 ? cv::INTER_AREA : cv::INTER_LINEAR);
		im = noise(big.cols, big.rows);
		for (size_t i = 0; i < im.px.size(); i++)
			im.px[i] = i % 4 == 3 ? 255 : (uint8_t)std::clamp(big.data[i] + im.px[i] / 5 - 25, 0, 255);
		face = {(f.x - cut.x) * k, (f.y - cut.y) * k, f.w * k, f.h * k};
	}
	/* x is the centre of the face, as a share of the width. */
	blurry::Rect put(Image &room, float x) const
	{
		const int px = (int)(x * room.w - face.x - face.w / 2), py = (int)(room.h * 0.3f - face.y);
		for (int y = std::max(0, -py); y < im.h && y + py < room.h; y++)
			for (int i = std::max(0, -px); i < im.w && i + px < room.w; i++)
				memcpy(&room.px[((size_t)(y + py) * room.w + i + px) * 4], im.at(i, y), 4);
		return {px + face.x, py + face.y, face.w, face.h};
	}
};

/* Saves a lock made from another photo of the same person, before the plugin starts. */
static void prepare_lock(const std::string &data, const std::string &people, obs_module_t *module)
{
	blurry::FaceDetector detector;
	blurry::FaceRecognizer recognizer;
	std::string error;
	check(detector.load(data + "/models/face_detection_yunet_2023mar.onnx", error) &&
		      recognizer.load(data + "/models/face_recognition_sface_2021dec.onnx", error),
	      "models load " + error);
	std::vector<blurry::Signature> known;
	for (float height : {60.0f, 80.0f, 100.0f, 120.0f}) {
		const Person p(detector, people + "/collins-b.jpg", height);
		blurry::SmallImage s;
		s.width = p.im.w;
		s.height = p.im.h;
		s.bgra = p.im.px;
		blurry::Quality q;
		for (const auto &d : detector.detect(s))
			if (d.score > 0.7f)
				known.push_back(recognizer.signature(s, d, q));
	}
	char *folder = obs_module_get_config_path(module, "");
	char *file = obs_module_get_config_path(module, "face.lock");
	os_mkdirs(folder);
	blurry::Lock::instance().use_file(file);
	blurry::Lock::instance().lock(known, true);
	check(os_file_exists(file), "a face is saved for the plugin to find");
	bfree(file);
	bfree(folder);
}

static void test_guests(const std::string &data, const std::string &people, int w, int h)
{
	const std::string at = std::to_string(w) + "x" + std::to_string(h);
	blurry::FaceDetector detector;
	std::string error;
	detector.load(data + "/models/face_detection_yunet_2023mar.onnx", error);
	const bool tiny = w < blurry::kTinyWidth;
	/* A tiny camera shows enough of a guest only when they sit close. */
	const float tall = h * (tiny ? 0.45f : 0.26f);
	const Person me(detector, people + "/collins-a.png", tall), guest(detector, people + "/ochoa-a.jpg", tall);
	Image wall = noise(w, h);
	for (size_t i = 0; i < wall.px.size(); i++)
		if (i % 4 != 3)
			wall.px[i] = (uint8_t)(110 + wall.px[i] / 8);

	Rig rig;
	obs_source_set_async_unbuffered(rig.camera, true); /* as OBS does for webcams */
	std::deque<Shot> mine, theirs;
	int frames = 0, exposed = 0, clear = 0, counted = 0, gaps = 0;
	float worst = 0;
	double detect = 0;
	Image last;
	uint64_t gap_at = 0;
	int shown = -1;
	bool frozen = false;
	int number = 0;
	auto act = [&](float x, float gx) {
		if (tiny && frames % 3) { /* ten pictures a second */
			mine.push_back(mine.back());
			theirs.push_back(theirs.back());
		} else {
			Shot s;
			number += !frozen;
			s.im = wall;
			for (int y = h - 8; y < h; y++) /* a frame number in the corner */
				memset(&s.im.px[(size_t)y * w * 4], number % 250, 32);
			const blurry::Rect g = guest.put(s.im, gx);
			s.face = me.put(s.im, x);
			mine.push_back(s);
			s.face = g;
			theirs.push_back(std::move(s));
		}
		if (mine.size() > 12) {
			mine.pop_front();
			theirs.pop_front();
		}
		last = step(rig.camera, mine.back().im, w, h);
		/* This computer may not keep up with uncompressed 4K. If the picture OBS shows
		 * skips more than 0.15 s, guests are rightly hidden for a moment, so the next two
		 * seconds are not counted. */
		const uint64_t now = os_gettime_ns();
		const uint8_t *mark = blank(last) ? nullptr : last.at(3, h - 4);
		if (mark && mark[0] == mark[1] && mark[1] == mark[2]) {
			const int moved = (mark[0] - shown + 250) % 250;
			if (shown >= 0 && moved > 4 && moved < 125) {
				gap_at = now;
				gaps++;
			}
			shown = mark[0];
		}
		frames++;
		detect = std::max(detect, status(rig.filter).detect_ms);
		if (blank(last))
			return;
		const float bare = bare_share(last, mine);
		worst = std::max(worst, bare);
		exposed += bare > 0.03f;
		if (now - gap_at > 2000000000ULL) {
			counted++;
			clear += bare_share(last, theirs) > 0.9f;
		}
	};
	auto sway = [](int i) { return 0.27f + 0.05f * std::sin(i * 0.1f); };
	for (int i = 0; i < 60; i++)
		act(sway(i), 0.73f);
	clear = counted = 0;
	for (int i = 60; i < 120; i++)
		act(sway(i), 0.73f);
	printf("      %s: guest clear in %d of %d frames (%d skips in the camera picture), worst match of my face %.1f%%, detection up to %.0f ms, delay %d ms\n", at.c_str(),
	       clear, counted, gaps, worst * 100, detect, status(rig.filter).delay_ms);
	check(clear >= counted * 0.9f && (counted >= 20 || h > 1080), at + ": the guest is clear");
	check(status(rig.filter).key == "Blurry.Status.Locked", at + ": status says I am locked");
	if (getenv("BLURRY_SAVE"))
		save_bmp(getenv("BLURRY_SAVE") + ("/guests-" + at + ".bmp"), last);

	press("Blurry.Everyone");
	for (int i = 0; i < 20; i++)
		act(sway(i), 0.73f);
	clear = 0;
	for (int i = 20; i < 40; i++)
		act(sway(i), 0.73f);
	check(clear == 0, at + ": Blur every face hides the guest too");
	press("Blurry.Everyone");
	for (int i = 0; i < 60; i++)
		act(sway(i), 0.73f);
	clear = counted = 0;
	for (int i = 60; i < 70; i++)
		act(sway(i), 0.73f);
	check(clear >= counted * 0.7f, at + ": the guest is clear again after that");

	/* We swap seats, then do it again while the camera is frozen. */
	auto settle = [&](float x, float gx, const char *what) {
		int i = 0, run = 0;
		for (; i < 150 && run < 10; i++) {
			clear = 0;
			act(x + 0.01f * std::sin(i * 0.3f), gx); /* a picture that never changes counts as frozen */
			run = clear ? run + 1 : 0;
		}
		printf("      %s: %s, the guest is clear again after %d frames\n", at.c_str(), what, i - 10);
		check(run == 10, at + ": " + what + ", the guest becomes clear again");
	};
	for (int i = 0; i < 40; i++)
		act(0.27f + 0.46f * i / 39, 0.73f - 0.46f * i / 39);
	settle(0.73f, 0.27f, "after swapping seats");
	for (int round = 0; round < 5; round++) {
		const bool right = round % 2 == 0;
		frozen = round < 3; /* the very same picture; after that, a hard cut in live video */
		for (int i = 0; i < 8 + round % 3 * 8; i++)
			act(right ? 0.73f : 0.27f, right ? 0.27f : 0.73f);
		frozen = false;
		settle(right ? 0.27f : 0.73f, right ? 0.73f : 0.27f, round < 3 ? "after swapping during a freeze" : "after a hard cut");
	}
	check(exposed == 0, at + ": I am never exposed in " + std::to_string(frames) + " frames (worst " +
				    std::to_string((int)(worst * 100)) + "%)");
}

/* Pixelating one area must leave the rest of the picture untouched. */
static void test_region(const std::string &effect)
{
	const Image in = noise(1280, 720);
	obs_enter_graphics();
	const uint8_t *data = in.px.data();
	gs_texture_t *tex = gs_texture_create(in.w, in.h, GS_BGRA, 1, &data, 0);
	auto *renderer = new PixelateRenderer;
	check(renderer->load(effect.c_str()), "renderer loads");
	obs_leave_graphics();

	for (const blurry::Rect &face : {blurry::Rect{500, 200, 180, 230}, blurry::Rect{-40, -30, 200, 240}}) {
		blurry::Plan plan;
		plan.whole_frame = false;
		plan.regions = {blurry::face_region(face, face.w, 1.6f, 50)};
		const blurry::Region oval = plan.regions[0];
		const blurry::Rect a = oval.area;
		auto shot = [&] {
			return render(in.w, in.h, [&] {
				renderer->compose(tex, in.w, in.h, plan, 50);
				gs_effect_t *e = obs_get_base_effect(OBS_EFFECT_DEFAULT);
				gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), renderer->texture());
				while (gs_effect_loop(e, "Draw"))
					gs_draw_sprite(renderer->texture(), 0, in.w, in.h);
			});
		};
		const Image cut = shot();
		plan.regions[0].corner_w = plan.regions[0].corner_h = 0; /* the same blocks without the outline */
		const Image out = shot();
		bool outside = !out.px.empty();
		for (int y = 0; y < in.h && outside; y++)
			for (int x = 0; x < in.w && outside; x++)
				if (x < a.x || y < a.y || x >= a.x + a.w || y >= a.y + a.h)
					outside = memcmp(out.at(x, y), in.at(x, y), 3) == 0;
		check(is_mosaic(out, in, plan.regions[0]), "area is pixelated");
		int wrong_in = 0, wrong_out = 0, inside = 0;
		for (int y = 0; y < in.h && !cut.px.empty(); y++)
			for (int x = 0; x < in.w; x++) {
				const float px = x + 0.5f, py = y + 0.5f;
				if (oval.covers(px, py)) {
					inside++;
					for (int c = 0; c < 3; c++)
						wrong_in += std::abs(cut.at(x, y)[c] - out.at(x, y)[c]) > 2;
				} else if (!oval.covers(px - 1, py) && !oval.covers(px + 1, py) && !oval.covers(px, py - 1) && !oval.covers(px, py + 1)) {
					wrong_out += memcmp(cut.at(x, y), in.at(x, y), 3) != 0;
				}
			}
		check(inside > 1000 && !wrong_in, "everything inside the oval is pixelated");
		check(inside > 1000 && !wrong_out, "the picture right outside the oval is clear");
		check(outside, "picture outside the area is untouched");
		check(a.x <= face.x && a.y <= face.y && a.x + a.w >= face.x + face.w && a.y + a.h >= face.y + face.h,
		      "area covers the whole face box");
	}
	obs_enter_graphics();
	delete renderer;
	gs_texture_destroy(tex);
	obs_leave_graphics();
}

/* Pictures for comparing with the reference look by eye. */
static void save_samples(const std::string &effect, const char *picture, const std::string &folder)
{
	obs_enter_graphics();
	gs_texture_t *tex = gs_texture_create_from_file(picture);
	auto *renderer = new PixelateRenderer;
	renderer->load(effect.c_str());
	const int w = tex ? gs_texture_get_width(tex) : 0, h = tex ? gs_texture_get_height(tex) : 0;
	obs_leave_graphics();
	check(w > 0, "sample picture opens");
	/* A face-sized box over the hoodie zip and cords, which have clear detail. */
	const blurry::Rect face{w * 0.38f, h * 0.60f, w * 0.224f, h * 0.36f};
	for (int intensity : {1, 50, 99, 100}) {
		blurry::Plan plan;
		plan.whole_frame = false;
		plan.regions = {blurry::face_region(face, face.w, 1.3f, intensity)};
		const Image out = render(w, h, [&] {
			renderer->compose(tex, w, h, plan, intensity);
			gs_effect_t *e = obs_get_base_effect(OBS_EFFECT_DEFAULT);
			gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), renderer->texture());
			while (gs_effect_loop(e, "Draw"))
				gs_draw_sprite(renderer->texture(), 0, w, h);
		});
		save_bmp(folder + "/sample-" + std::to_string(intensity) + ".bmp", out);
	}
	obs_enter_graphics();
	delete renderer;
	gs_texture_destroy(tex);
	obs_leave_graphics();
}

/* obs-smoke <blurry.dll> <data folder> <test> [arguments] */
int main(int argc, char **argv)
{
	if (argc < 4)
		return 2;
	const std::string data = argv[2], test = argv[3];
	setvbuf(stdout, nullptr, _IONBF, 0);
	base_set_log_handler(
		[](int level, const char *format, va_list args, void *) {
			if (level <= LOG_WARNING || strncmp(format, "[blurry]", 8) == 0) {
				vprintf(format, args);
				printf("\n");
			}
		},
		nullptr);
	if (!obs_startup("en-US", getenv("BLURRY_TEST_CONFIG"), nullptr))
		return 2;

	struct obs_video_info ovi = {};
	ovi.graphics_module = "libobs-d3d11";
	ovi.fps_num = 60; /* ticks at least once per test frame */
	ovi.fps_den = 1;
	ovi.base_width = ovi.output_width = 640;
	ovi.base_height = ovi.output_height = 360;
	ovi.output_format = VIDEO_FORMAT_NV12;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.scale_type = OBS_SCALE_BICUBIC;
	ovi.gpu_conversion = true;
	if (obs_reset_video(&ovi) != OBS_VIDEO_SUCCESS) {
		printf("FAIL  graphics did not start\n");
		obs_shutdown();
		return 2;
	}

	obs_module_t *module = nullptr;
	const int opened = obs_open_module(&module, argv[1], argv[2]);
	if (test == "guests" && argc > 6 && opened == MODULE_SUCCESS)
		prepare_lock(data, argv[4], module);
	check(opened == MODULE_SUCCESS && obs_init_module(module), "plugin loads in OBS " + std::string(obs_get_version_string()));
	register_camera();
	obs_add_main_render_callback(Screen::draw, &screen);
	if (test == "sizes") {
		test_sizes(Expect::kWholeFrame, "whole");
	} else if (test == "no-shader") {
		test_sizes(Expect::kBlank, "everyone");
	} else if (test == "no-model") {
		test_sizes(Expect::kWholeFrame, "everyone");
	} else if (test == "panic") {
		const char *name = obs_source_get_display_name("blurry_filter");
		check(name && strcmp(name, "Blurry") == 0, "filter is listed as Blurry");
		test_panic();
		test_region(data + "/pixelate.effect");
	} else if (test == "saved-key") {
		obs_data_array_t *keys = obs_hotkey_save(panic_hotkey());
		check(obs_data_array_count(keys) == 1, "panic key is remembered after a restart");
		obs_data_array_release(keys);
	} else if (test == "face" && argc > 6) {
		test_face(argv[4], atoi(argv[5]), atoi(argv[6]));
	} else if (test == "guests" && argc > 6) {
		test_guests(data, argv[4], atoi(argv[5]), atoi(argv[6]));
	} else if (test == "samples" && argc > 5) {
		save_samples(data + "/pixelate.effect", argv[4], argv[5]);
	}

	screen.close();
	obs_shutdown();
	check(bnum_allocs() == 0, "no memory leaks");
	return failures ? 1 : 0;
}
