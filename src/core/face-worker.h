/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "enrollment.h"
#include "face-recognizer.h"
#include "lock.h"
#include "tracker.h"

namespace blurry {

/* Runs detection away from the OBS graphics thread, which must never wait for it. */
class FaceWorker {
public:
	~FaceWorker();

	void start(const std::string &detector_path, const std::string &recognizer_path);
	void set_rules(const TrackRules &rules);

	/* Hands over a frame. If the worker is behind, older waiting frames are dropped;
	 * plan_frame() covers the gaps. */
	void submit(uint64_t frame, double time, int width, int height, SmallImage &&image);

	/* A used picture buffer of this many bytes. New memory for every frame is slow. */
	std::vector<unsigned char> buffer(size_t bytes);

	/* Forgets everything, for a new camera size or a source that was hidden. */
	void reset();

	bool plan(uint64_t frame, float coverage, int intensity, Plan &plan);

	bool failed() const { return error; }
	std::string error_text();
	bool whole_frame(); /* true while everything is hidden */
	bool me_found() const { return me; }

	/* For the lock dialog. */
	struct Picture {
		int track = 0;
		int width = 0, height = 0;
		std::vector<unsigned char> bgra;
	};
	struct Progress {
		std::vector<Picture> people;
		Enrollment::Step step = Enrollment::kFailed;
		int samples = 0;
	};
	void watch(bool on); /* collect a picture of each visible face */
	Progress progress();
	void enroll(int track, bool remember);
	void cancel_enroll();
	float last_ms() const { return milliseconds; }
	/* Usual time between new camera pictures, in seconds. */
	float camera_pace() const { return pace; }

	enum Fault { kNone, kStall, kThrow };
	std::atomic<int> fault{kNone}; /* tests only */

private:
	struct Job {
		uint64_t frame = 0;
		double time = 0;
		int width = 0, height = 0;
		unsigned generation = 0;
		SmallImage image;
	};
	void run(std::string detector_path, std::string recognizer_path);
	void identify();
	void recycle(std::vector<unsigned char> &&used);
	void collect_pictures(const Tracker &tracker, const SmallImage &image);

	/* One face at a time is identified on a second thread, so that a slow answer never
	 * holds up finding faces. */
	enum class Stage { kIdle, kAsked, kAnswered };
	struct Question {
		Stage stage = Stage::kIdle;
		Tracker::Check check;
		SmallImage image;
		Lock::Signatures known;
		float match = 0;
		bool good = false;
	};
	FaceRecognizer recognizer;
	std::mutex recognizer_mutex;
	std::mutex question_mutex;
	std::condition_variable asked;
	Question question;
	bool question_stop = false;

	std::mutex spare_mutex;
	std::vector<std::vector<unsigned char>> spare;

	std::thread thread;
	std::mutex mutex;
	std::condition_variable wake;
	bool stop = false, waiting = false;
	Job next;
	unsigned generation = 0;
	std::deque<Analysis> known;
	std::string message;
	TrackRules rules;
	bool watching = false;
	std::vector<Picture> people;
	int enroll_track = 0;
	bool enroll_remember = false, enroll_cancel = false;
	Enrollment::Step step = Enrollment::kFailed;
	int samples = 0;
	std::atomic<bool> me{false};
	std::atomic<bool> error{false};
	std::atomic<float> milliseconds{0};
	std::atomic<float> pace{1.0f / 30};
};

} // namespace blurry
