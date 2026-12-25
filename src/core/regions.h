/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <vector>

namespace blurry {

struct Rect {
	float x = 0, y = 0, w = 0, h = 0;
};

/* One area to cover, made of whole square blocks. */
struct Region {
	Rect area;
	int cols = 1;
	int rows = 1;
	/* A face-shaped oval inside the area. Every block it touches is drawn whole, so the
	 * blocks themselves make the shape. It gets longer when the cover joins two places, but
	 * its ends stay the size of a face. No corners means the whole area. */
	Rect oval;
	float corner_w = 0, corner_h = 0;

	/* Size of the blocks that make the outline. 0 for a solid cover, which has a smooth one. */
	float outline_block() const { return cols * rows > 1 ? area.w / cols : 0; }
	bool covers(float x, float y) const;
};

/* What to draw for one frame. */
struct Plan {
	bool whole_frame = true;
	std::vector<Region> regions;
};

constexpr int kSolid = 1;

/* Blocks across a face for intensity 1..100: 16 at 1, 10 at 50, 4 at 99, solid at 100. */
float blocks_across(int intensity);

/* Covers the frame. Blocks are sized as if a face filled the frame's height. */
Region whole_frame_region(int width, int height, int intensity);

/* Covers a detected face box, grown by coverage (1.6 = 160%), using whole blocks.
 * face_width sets the block size and may be steadier than the box itself. */
Region face_region(const Rect &face, float face_width, float coverage, int intensity);

} // namespace blurry
