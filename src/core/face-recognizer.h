/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "face-detector.h"

namespace blurry {

using Signature = std::array<float, 128>;

/* How far a face can be trusted as evidence about who it is. */
struct Quality {
	float width = 0;     /* face width in pixels, not counting any enlarging */
	float least_width = 40; /* narrower faces say too little */
	float turn = 0;      /* 0 facing the camera, 1 fully side-on */
	float sharpness = 0;
	float brightness = 0;
	float score = 0;     /* how sure the detector is that it is a face */
	bool complete = false; /* no part is cut off by the edge of the picture */
	/* Good enough to rule someone out. */
	bool good() const
	{
		return complete && score > 0.8f && width >= least_width && turn < 0.45f && sharpness > 40 && brightness > 45 && brightness < 230;
	}
};

/* Turns a face into a signature with SFace. */
class FaceRecognizer {
public:
	FaceRecognizer();
	~FaceRecognizer();

	bool load(const std::string &path, std::string &error);
	Signature signature(const SmallImage &image, const Detection &face, Quality &quality);

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

float similarity(const Signature &a, const Signature &b);

/* -1 looking to the picture's left, 1 to its right; and up/down as nose height, 0..1. */
void head_pose(const Detection &face, float &turn, float &nod);

} // namespace blurry
