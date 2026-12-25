/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <obs-module.h>

#include "core/regions.h"

/* Draws a camera texture with parts of it pixelated. All calls need the graphics
 * context, except the constructor. */
class PixelateRenderer {
public:
	~PixelateRenderer();

	bool load(const char *effect_path);

	/* Composes the plan into an internal texture. Returns false on any problem, and
	 * then texture() is null so that nothing can be shown by mistake. */
	bool compose(gs_texture_t *camera, uint32_t width, uint32_t height, const blurry::Plan &plan, int intensity);

	/* Draws a small copy of the camera into target. */
	bool shrink(gs_texrender_t *target, gs_texture_t *camera, uint32_t width, uint32_t height);

	gs_texture_t *texture() const { return ready ? gs_texrender_get_texture(output) : nullptr; }
	uint32_t width() const { return out_width; }
	uint32_t height() const { return out_height; }
	void reset() { ready = false; }

private:
	bool make_mosaic(gs_texrender_t *target, gs_texture_t *camera, uint32_t width, uint32_t height,
			 const blurry::Region &region);
	void draw(gs_texture_t *tex, const char *technique, float x, float y, float w, float h);

	gs_effect_t *effect = nullptr;
	gs_texrender_t *output = nullptr;
	std::vector<gs_texrender_t *> mosaics;
	uint32_t out_width = 0, out_height = 0;
	bool ready = false;
};
