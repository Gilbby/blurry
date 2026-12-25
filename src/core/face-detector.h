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

#include "regions.h"

namespace blurry {

using Look = std::array<float, 8 * 8 * 3>; /* a tiny colour picture */

struct Detection {
	Rect box;
	float score = 0;
	float landmarks[10] = {}; /* eyes, nose, mouth corners as x,y pairs */
	Look look{};
	bool has_look = false;
};

/* Widest picture given to the detector. Larger costs far more time for no better cover. */
constexpr int kAnalysisWidth = 480;

/* A camera image shrunk for analysis. BGRA, tightly packed. */
struct SmallImage {
	std::vector<unsigned char> bgra;
	int width = 0, height = 0;
	float scale = 1; /* camera pixels per pixel here */
};

/* A tiny camera picture, enlarged. Eyes and mouth are found more exactly that way, though
 * it adds no detail. Bigger pictures come back unchanged. */
constexpr int kTinyWidth = 240;
/* Narrowest face used to tell people apart there. Measured with people-test's "tiny" mode: no
 * mistakes when the face is sharp enough, many when it is not, so that limit stays. */
constexpr float kTinyFace = 24;
SmallImage enlarge(SmallImage image, int times = 3);

/* Adds each face's look, for noticing that someone else is suddenly there. */
void add_looks(const SmallImage &image, std::vector<Detection> &faces);
/* 1 is the same, 0 unrelated. Also 1 if either has no look. */
float same_look(const Detection &a, const Detection &b);

/* Finds faces with YuNet. Boxes come back in camera pixels. */
class FaceDetector {
public:
	FaceDetector();
	~FaceDetector();

	/* Reads the model once and checks its SHA-256. */
	bool load(const std::string &path, std::string &error);
	std::vector<Detection> detect(const SmallImage &image);

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

} // namespace blurry
