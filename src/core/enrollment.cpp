/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "enrollment.h"

#include <algorithm>
#include <cmath>

namespace blurry {

static constexpr int kPerStep = 2;
static constexpr double kStepSeconds = 5;
static constexpr double kPatience = 3.5; /* then any clear look will do */
static constexpr int kFewest = 4;

void Enrollment::begin(int track, double time)
{
	*this = Enrollment();
	track_ = track;
	step_ = kStraight;
	step_start = last_seen = time;
}

void Enrollment::next(double time)
{
	step_ = (Step)(step_ + 1);
	in_step = 0;
	step_start = time;
	if (step_ == kDone && count() < kFewest)
		step_ = kFailed;
}

bool Enrollment::wants(const Detection &face, double time)
{
	if (!active() || face.score < 0.7f || time - last_sample < 0.2)
		return false;
	float turn, nod;
	head_pose(face, turn, nod);
	bool right_way = false;
	switch (step_) {
	case kStraight:
		right_way = std::fabs(turn) < 0.25f;
		break;
	/* Webcam previews may be mirrored, so either side will do as long as both are seen. */
	case kLeft:
	case kRight:
		right_way = std::fabs(turn) > 0.25f;
		break;
	case kUp:
		right_way = nod < base_nod - 0.05f;
		break;
	case kDown:
		right_way = nod > base_nod + 0.05f;
		break;
	default:
		break;
	}
	right_way = right_way || time - step_start > kPatience;
	pending_nod = nod;
	if (right_way)
		last_sample = time;
	return right_way;
}

void Enrollment::add(const Signature &s, const Quality &quality)
{
	if (!active() || quality.sharpness < 20 || quality.width < std::min(30.0f, quality.least_width) || !quality.complete)
		return;
	/* Someone else may have taken over the track. */
	if (!samples.empty()) {
		float best = -1;
		for (const Signature &k : samples)
			best = std::max(best, similarity(k, s));
		if (best < 0.35f)
			return;
	}
	if (step_ == kStraight)
		base_nod = in_step ? (base_nod + pending_nod) / 2 : pending_nod;
	samples.push_back(s);
	in_step++;
}

void Enrollment::tick(bool face_visible, double time)
{
	if (!active())
		return;
	if (face_visible)
		last_seen = time;
	if (time - last_seen > 2.0) {
		step_ = kFailed;
		return;
	}
	if (in_step >= kPerStep) {
		next(time);
	} else if (time - step_start > kStepSeconds) {
		if (step_ == kStraight && !in_step)
			step_ = kFailed;
		else
			next(time);
	}
}

} // namespace blurry
