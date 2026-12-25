/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pixelate-renderer.h"

#include <plugin-support.h>

using blurry::Region;

PixelateRenderer::~PixelateRenderer()
{
	for (gs_texrender_t *m : mosaics)
		gs_texrender_destroy(m);
	gs_texrender_destroy(output);
	gs_effect_destroy(effect);
}

bool PixelateRenderer::load(const char *effect_path)
{
	char *errors = nullptr;
	effect = effect_path ? gs_effect_create_from_file(effect_path, &errors) : nullptr;
	if (!effect)
		obs_log(LOG_ERROR, "pixelate shader failed to load: %s", errors ? errors : "file not found");
	bfree(errors);
	output = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	return effect && output;
}

void PixelateRenderer::draw(gs_texture_t *tex, const char *technique, float x, float y, float w, float h)
{
	gs_effect_set_texture(gs_effect_get_param_by_name(effect, "image"), tex);
	gs_matrix_push();
	gs_matrix_translate3f(x, y, 0.0f);
	gs_matrix_scale3f(w, h, 1.0f);
	while (gs_effect_loop(effect, technique))
		gs_draw_sprite(nullptr, 0, 1, 1);
	gs_matrix_pop();
}

bool PixelateRenderer::make_mosaic(gs_texrender_t *target, gs_texture_t *camera, uint32_t width, uint32_t height,
				   const Region &r)
{
	struct vec2 pos, size, grid;
	vec2_set(&pos, r.area.x / width, r.area.y / height);
	vec2_set(&size, r.area.w / width, r.area.h / height);
	vec2_set(&grid, (float)r.cols, (float)r.rows);

	gs_texrender_reset(target);
	if (!gs_texrender_begin(target, r.cols, r.rows))
		return false;
	gs_ortho(0.0f, (float)r.cols, 0.0f, (float)r.rows, -100.0f, 100.0f);
	gs_effect_set_vec2(gs_effect_get_param_by_name(effect, "area_pos"), &pos);
	gs_effect_set_vec2(gs_effect_get_param_by_name(effect, "area_size"), &size);
	gs_effect_set_vec2(gs_effect_get_param_by_name(effect, "grid"), &grid);
	draw(camera, "Average", 0, 0, (float)r.cols, (float)r.rows);
	gs_texrender_end(target);
	return gs_texrender_get_texture(target) != nullptr;
}

bool PixelateRenderer::shrink(gs_texrender_t *target, gs_texture_t *camera, uint32_t width, uint32_t height)
{
	if (!effect || !target || !camera)
		return false;
	struct vec2 size;
	vec2_set(&size, (float)width, (float)height);
	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	gs_texrender_reset(target);
	const bool begun = gs_texrender_begin(target, width, height);
	if (begun) {
		gs_ortho(0.0f, (float)width, 0.0f, (float)height, -100.0f, 100.0f);
		gs_effect_set_vec2(gs_effect_get_param_by_name(effect, "grid"), &size);
		draw(camera, "Shrink", 0, 0, (float)width, (float)height);
		gs_texrender_end(target);
	}
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(srgb);
	return begun;
}

bool PixelateRenderer::compose(gs_texture_t *camera, uint32_t width, uint32_t height, const blurry::Plan &plan,
			       int intensity)
{
	ready = false;
	if (!effect || !output || !camera || !width || !height)
		return false;

	std::vector<Region> regions;
	if (plan.whole_frame)
		regions.push_back(blurry::whole_frame_region((int)width, (int)height, intensity));
	else
		regions = plan.regions;

	while (mosaics.size() < regions.size())
		mosaics.push_back(gs_texrender_create(GS_BGRA, GS_ZS_NONE));

	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);

	bool ok = true;
	for (size_t i = 0; i < regions.size() && ok; i++)
		ok = make_mosaic(mosaics[i], camera, width, height, regions[i]);

	gs_texrender_reset(output);
	if (ok && gs_texrender_begin(output, width, height)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)width, 0.0f, (float)height, -100.0f, 100.0f);
		if (!plan.whole_frame)
			draw(camera, "Copy", 0, 0, (float)width, (float)height);
		/* Blocks outside the oval are see-through. */
		gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		for (size_t i = 0; i < regions.size(); i++) {
			const blurry::Rect &a = regions[i].area, &o = regions[i].oval;
			struct vec2 size, middle, half, corner;
			vec2_set(&size, a.w, a.h);
			vec2_set(&middle, o.x + o.w / 2 - a.x, o.y + o.h / 2 - a.y);
			vec2_set(&half, o.w / 2, o.h / 2);
			vec2_set(&corner, regions[i].corner_w, regions[i].corner_h);
			gs_effect_set_vec2(gs_effect_get_param_by_name(effect, "pixels"), &size);
			gs_effect_set_vec2(gs_effect_get_param_by_name(effect, "oval_middle"), &middle);
			gs_effect_set_vec2(gs_effect_get_param_by_name(effect, "oval_half"), &half);
			gs_effect_set_vec2(gs_effect_get_param_by_name(effect, "oval_corner"), &corner);
			gs_effect_set_float(gs_effect_get_param_by_name(effect, "oval_block"), regions[i].outline_block());
			draw(gs_texrender_get_texture(mosaics[i]), "Blocks", a.x, a.y, a.w, a.h);
		}
		gs_texrender_end(output);
		out_width = width;
		out_height = height;
		ready = true;
	}

	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(srgb);
	return ready;
}
