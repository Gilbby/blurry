/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cstdint>
#include <deque>
#include <vector>

#include "face-detector.h"
#include "regions.h"

namespace blurry {

struct TrackedFace {
	int track = 0;
	Rect box;       /* everything that must be covered */
	float size = 0; /* steady face width, used for the block size */
};

/* What is known about one camera frame. */
struct Analysis {
	uint64_t frame = 0;
	bool whole_frame = true;
	std::vector<TrackedFace> faces; /* only the ones to hide */
};

enum class Who { kUnknown, kMe, kGuest };

struct TrackRules {
	bool only_me = false;   /* hide the locked person, and clear faces proven to be someone else */
	bool keep_area = false; /* when the locked person is lost, keep the last area instead of hiding all */
	bool operator==(const TrackRules &o) const { return only_me == o.only_me && keep_area == o.keep_area; }
};

/* Follows faces between frames, remembers who each one is, and decides when hiding only
 * the faces is not safe. Whenever it is unsure, the answer is to hide. */
class Tracker {
public:
	/* time in seconds; width and height of the camera picture */
	Analysis update(uint64_t frame, double time, int width, int height, const std::vector<Detection> &found);
	void reset();
	void set_rules(const TrackRules &rules);
	/* Nobody was watching for a moment, so people may have changed places unseen. */
	void interrupted();

	/* The face most in need of an identity check, if any. Answer with report(). */
	struct Check {
		int track = 0;
		unsigned doubts = 0; /* how often it had been doubted by then */
		Detection face;
	};
	bool next_check(Check &check) const;
	/* good: the face was clear enough to rule someone out. The answer may come some frames
	 * later, and is ignored if the track may have changed person since. */
	void report(const Check &check, float similarity, bool good);

	struct Face {
		int track;
		Who who;
		Detection face;
	};
	std::vector<Face> visible() const;
	bool me_found() const;
	double camera_pace() const { return pace; }

	static constexpr double kHoldSeconds = 1.5;
	static constexpr int kConfirmHits = 5;
	/* Measured with tests/people-test: strangers reached 0.40 and averaged 0.1, other
	 * photos of the same person averaged 0.7. */
	static constexpr float kSurelyMe = 0.50f;
	static constexpr float kMaybeMe = 0.33f; /* a guest never scores this */
	static constexpr float kGuestAverage = 0.25f;
	static constexpr int kGuestChecks = 5;
	/* While I am nowhere to be seen, a new face could be me in sunglasses. */
	static constexpr float kStrictAverage = 0.16f;
	static constexpr int kStrictChecks = 10;
	/* A face less like the last picture of it than this may be someone else, for example
	 * after a video source cuts to another view. People sitting still scored 0.89 or more
	 * against themselves, and at most 0.82 against each other. */
	static constexpr float kSameLook = 0.85f;
	float lowest_look = 1; /* tests only */

private:
	struct Track {
		int id = 0;
		Rect raw, smooth;
		Rect path; /* where it seems to have come from, if it is new */
		Detection last;
		float vx = 0, vy = 0; /* camera pixels per second */
		float size = 0;
		int replaces = 0; /* the track it seems to continue, if it is new */
		int hits = 0;
		double seen = 0;
		bool leaving = false;

		Who who = Who::kUnknown;
		std::vector<float> scores; /* recent good checks that did not match */
		int misses = 0;            /* the same, for a face believed to be me */
		bool shaky = false;        /* me, but it may have swapped with someone since */
		bool was_guest = false;    /* a guest who then vanished without anyone near */
		double checked = 0;
		unsigned doubts = 0;
		bool confirmed() const { return hits >= kConfirmHits; }
	};
	void doubt(Track &t);
	bool me_elsewhere(const Track &t) const;

	TrackRules rules;
	std::vector<Track> tracks;
	int next_id = 1;
	int lost = 0;          /* people who vanished without leaving the picture */
	Rect lost_place;       /* where an unidentified person vanished */
	bool lost_me = false;  /* the locked person did */
	bool searching = true; /* nobody (or, when locked, not me) has been found yet */
	double last_time = 0;
	double pace = 1.0 / 30; /* usual time between camera pictures */
	double longest_gap() const;
};

/* Works out how to draw a frame from the analyses around it. Returns false if no
 * analysis reaches that frame yet, and then the frame must not be shown. */
bool plan_frame(const std::deque<Analysis> &known, uint64_t frame, float coverage, int intensity, Plan &plan);

} // namespace blurry
