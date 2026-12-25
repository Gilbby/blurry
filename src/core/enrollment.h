/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <vector>

#include "face-recognizer.h"

namespace blurry {

/* Collects signatures of one person while they look in different directions. */
class Enrollment {
public:
	enum Step { kStraight, kLeft, kRight, kUp, kDown, kDone, kFailed };

	void begin(int track, double time);
	void cancel() { step_ = kFailed; }
	bool active() const { return step_ < kDone; }
	Step step() const { return step_; }
	int track() const { return track_; }
	int count() const { return (int)samples.size(); }

	/* True when this frame's face is worth turning into a signature. */
	bool wants(const Detection &face, double time);
	void add(const Signature &s, const Quality &quality);
	/* Call for every frame; moves on when a direction takes too long. */
	void tick(bool face_visible, double time);

	std::vector<Signature> samples;

private:
	void next(double time);

	int track_ = 0;
	Step step_ = kFailed;
	int in_step = 0;
	double step_start = 0, last_sample = 0, last_seen = 0;
	float base_nod = 0.5f;
	float pending_nod = 0.5f;
};

} // namespace blurry
