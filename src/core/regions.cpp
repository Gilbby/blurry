/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "regions.h"

#include <algorithm>
#include <cmath>

namespace blurry {

static constexpr float kMinBlock = 4.0f;
/* An oval leaves out the corners, so it is a little larger than the box it stands for. */
static constexpr float kOvalMargin = 1.1f;
static constexpr float kFaceShape = 1.3f; /* height for each width */

bool Region::covers(float x, float y) const
{
	if (x < area.x || y < area.y || x >= area.x + area.w || y >= area.y + area.h)
		return false;
	if (corner_w <= 0 || corner_h <= 0)
		return true;
	/* Judge a block by its point nearest to the middle of the oval. */
	const float block = outline_block();
	if (block > 0) {
		x = area.x + (std::floor((x - area.x) / block) + 0.5f) * block;
		y = area.y + (std::floor((y - area.y) / block) + 0.5f) * block;
	}
	const float dx = std::fabs(x - oval.x - oval.w / 2) - block / 2 - (oval.w / 2 - corner_w);
	const float dy = std::fabs(y - oval.y - oval.h / 2) - block / 2 - (oval.h / 2 - corner_h);
	return dx <= corner_w && dy <= corner_h && std::hypot(std::max(0.0f, dx) / corner_w, std::max(0.0f, dy) / corner_h) <= 1.0f;
}

float blocks_across(int intensity)
{
	intensity = std::clamp(intensity, 1, 100);
	if (intensity == 100)
		return kSolid;
	return 16.0f - (intensity - 1) * 12.0f / 98.0f;
}

Region whole_frame_region(int width, int height, int intensity)
{
	Region r;
	if (width <= 0 || height <= 0)
		return r;
	const float blocks = blocks_across(intensity);
	if (blocks <= kSolid) {
		r.area = {0, 0, (float)width, (float)height};
		return r;
	}
	const float block = std::max(kMinBlock, std::round(height / blocks));
	r.cols = std::max(1, (int)std::ceil(width / block));
	r.rows = std::max(1, (int)std::ceil(height / block));
	r.area = {0, 0, r.cols * block, r.rows * block};
	return r;
}

Region face_region(const Rect &face, float face_width, float coverage, int intensity)
{
	Region r;
	coverage = std::max(1.0f, coverage);
	const float w = face.w * coverage * kOvalMargin, h = face.h * coverage * kOvalMargin;
	const float cx = face.x + face.w / 2, cy = face.y + face.h / 2;
	r.oval = {cx - w / 2, cy - h / 2, w, h};
	r.corner_w = std::min(w, face_width * coverage * kOvalMargin) / 2;
	r.corner_h = std::min(h, face_width * kFaceShape * coverage * kOvalMargin) / 2;
	const float blocks = blocks_across(intensity);
	if (blocks <= kSolid) {
		r.area = r.oval;
		return r;
	}
	const float block = std::max(kMinBlock, std::round(face_width / blocks));
	/* Snap to a fixed grid so blocks do not shimmer as the face moves. */
	const float x0 = std::floor((cx - w / 2) / block), y0 = std::floor((cy - h / 2) / block);
	const float x1 = std::ceil((cx + w / 2) / block), y1 = std::ceil((cy + h / 2) / block);
	r.cols = std::max(1, (int)(x1 - x0));
	r.rows = std::max(1, (int)(y1 - y0));
	r.area = {x0 * block, y0 * block, r.cols * block, r.rows * block};
	return r;
}

} // namespace blurry
