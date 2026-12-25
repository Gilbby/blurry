/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "face-worker.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <stdexcept>

#pragma warning(push, 0)
#include <opencv2/core/utility.hpp>
#include <opencv2/imgproc.hpp>
#pragma warning(pop)

#include "lock.h"

namespace blurry {

FaceWorker::~FaceWorker()
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		stop = true;
	}
	wake.notify_all();
	if (thread.joinable())
		thread.join();
}

void FaceWorker::start(const std::string &detector_path, const std::string &recognizer_path)
{
	thread = std::thread(&FaceWorker::run, this, detector_path, recognizer_path);
}

void FaceWorker::set_rules(const TrackRules &r)
{
	std::lock_guard<std::mutex> lock(mutex);
	rules = r;
}

void FaceWorker::watch(bool on)
{
	std::lock_guard<std::mutex> lock(mutex);
	watching = on;
	if (!on)
		people.clear();
}

FaceWorker::Progress FaceWorker::progress()
{
	std::lock_guard<std::mutex> lock(mutex);
	return {people, step, samples};
}

void FaceWorker::enroll(int track, bool remember)
{
	std::lock_guard<std::mutex> lock(mutex);
	enroll_track = track;
	enroll_remember = remember;
	enroll_cancel = false;
	step = Enrollment::kStraight;
	samples = 0;
}

void FaceWorker::cancel_enroll()
{
	std::lock_guard<std::mutex> lock(mutex);
	enroll_track = 0;
	enroll_cancel = true;
	step = Enrollment::kFailed;
}

void FaceWorker::collect_pictures(const Tracker &tracker, const SmallImage &image)
{
	std::vector<Picture> found;
	const cv::Mat all(image.height, image.width, CV_8UC4, const_cast<unsigned char *>(image.bgra.data()));
	for (const Tracker::Face &f : tracker.visible()) {
		const Rect &b = f.face.box;
		if (f.face.score < 0.6f)
			continue;
		const float k = 1.0f / image.scale;
		const cv::Rect area = cv::Rect((int)((b.x - b.w * 0.4f) * k), (int)((b.y - b.h * 0.3f) * k), (int)(b.w * 1.8f * k),
					       (int)(b.h * 1.6f * k)) &
				      cv::Rect(0, 0, all.cols, all.rows);
		if (area.width < 8 || area.height < 8)
			continue;
		cv::Mat picture;
		cv::resize(all(area), picture, cv::Size(120, 120 * area.height / area.width), 0, 0, cv::INTER_AREA);
		Picture p;
		p.track = f.track;
		p.width = picture.cols;
		p.height = picture.rows;
		p.bgra.assign(picture.data, picture.data + picture.total() * 4);
		found.push_back(std::move(p));
	}
	std::lock_guard<std::mutex> lock(mutex);
	if (watching)
		people = std::move(found);
}

static SmallImage smaller(const SmallImage &in, int width)
{
	if (in.width <= width)
		return in;
	SmallImage out;
	out.width = width;
	out.height = std::max(1, in.height * width / in.width);
	out.scale = in.scale * in.width / width;
	out.bgra.resize((size_t)out.width * out.height * 4);
	cv::Mat to(out.height, out.width, CV_8UC4, out.bgra.data());
	cv::resize(cv::Mat(in.height, in.width, CV_8UC4, const_cast<unsigned char *>(in.bgra.data())), to, to.size(), 0, 0,
		   cv::INTER_AREA);
	return out;
}

void FaceWorker::submit(uint64_t frame, double time, int width, int height, SmallImage &&image)
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		recycle(std::move(next.image.bgra)); /* a frame the worker never got to */
		next = {frame, time, width, height, generation, std::move(image)};
		waiting = true;
	}
	wake.notify_one();
}

void FaceWorker::reset()
{
	std::lock_guard<std::mutex> lock(mutex);
	generation++;
	waiting = false;
	known.clear();
}

bool FaceWorker::plan(uint64_t frame, float coverage, int intensity, Plan &out)
{
	if (error) {
		out = Plan(); /* whole frame */
		return true;
	}
	std::lock_guard<std::mutex> lock(mutex);
	/* Keep one analysis from before this frame; older ones are finished with. */
	while (known.size() > 2 && known[1].frame < frame)
		known.pop_front();
	return plan_frame(known, frame, coverage, intensity, out);
}

std::string FaceWorker::error_text()
{
	std::lock_guard<std::mutex> lock(mutex);
	return message;
}

bool FaceWorker::whole_frame()
{
	std::lock_guard<std::mutex> lock(mutex);
	return error || known.empty() || known.back().whole_frame;
}

std::vector<unsigned char> FaceWorker::buffer(size_t bytes)
{
	std::vector<unsigned char> out;
	{
		std::lock_guard<std::mutex> lock(spare_mutex);
		if (!spare.empty()) {
			out = std::move(spare.back());
			spare.pop_back();
		}
	}
	out.resize(bytes);
	return out;
}

void FaceWorker::recycle(std::vector<unsigned char> &&used)
{
	std::lock_guard<std::mutex> lock(spare_mutex);
	if (!used.empty() && spare.size() < 4)
		spare.push_back(std::move(used));
}

void FaceWorker::identify()
{
	for (;;) {
		SmallImage image;
		Detection face;
		Lock::Signatures known;
		{
			std::unique_lock<std::mutex> lock(question_mutex);
			asked.wait(lock, [&] { return question_stop || question.stage == Stage::kAsked; });
			if (question_stop)
				return;
			image = std::move(question.image);
			face = question.check.face;
			known = question.known;
		}
		float match = 0;
		bool good = false;
		try {
			Quality quality;
			std::lock_guard<std::mutex> lock(recognizer_mutex);
			match = best_match(*known, recognizer.signature(image, face, quality));
			good = quality.good();
		} catch (...) {
			good = false; /* counts as an unclear look */
		}
		recycle(std::move(image.bgra));
		std::lock_guard<std::mutex> lock(question_mutex);
		question.match = match;
		question.good = good;
		question.stage = Stage::kAnswered;
	}
}

void FaceWorker::run(std::string detector_path, std::string recognizer_path)
{
	/* A busy game must not delay this thread, or guests get hidden while it catches up. */
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
	/* More threads were no faster, and the rest of the processor is for games. */
	cv::setNumThreads(1);
	FaceDetector detector;
	Tracker tracker;
	Enrollment enrollment;
	bool remember = false;
	int pictures_due = 0;
	unsigned current = 0;
	std::vector<unsigned char> previous;
	Analysis last;
	TrackRules last_rules;
	bool last_sound = false;
	std::string problem;
	bool ok = false;
	try {
		ok = detector.load(detector_path, problem) && recognizer.load(recognizer_path, problem);
	} catch (...) {
		problem = "face model could not be opened";
	}
	if (!ok) {
		std::lock_guard<std::mutex> lock(mutex);
		message = problem;
		error = true;
		return;
	}

	std::thread helper(&FaceWorker::identify, this);
	struct Join {
		FaceWorker *w;
		std::thread &t;
		~Join()
		{
			{
				std::lock_guard<std::mutex> lock(w->question_mutex);
				w->question_stop = true;
			}
			w->asked.notify_one();
			t.join();
		}
	} join{this, helper};

	for (;;) {
		Job job;
		TrackRules now;
		bool pictures;
		int begin_track = 0;
		{
			std::unique_lock<std::mutex> lock(mutex);
			wake.wait(lock, [&] { return stop || (waiting && fault != kStall); });
			if (stop)
				return;
			job = std::move(next);
			waiting = false;
			now = rules;
			pictures = watching;
			std::swap(begin_track, enroll_track);
			if (begin_track)
				remember = enroll_remember;
			if (enroll_cancel)
				enrollment.cancel();
			enroll_cancel = false;
		}
		if (job.generation != current) {
			tracker.reset();
			current = job.generation;
			last_sound = false;
		}
		if (begin_track)
			enrollment.begin(begin_track, job.time);

		/* Everyone stays hidden while the lock window is open. */
		const Lock::Signatures locked = Lock::instance().get();
		now.only_me = now.only_me && locked && !pictures && !enrollment.active();

		/* OBS often draws a camera picture twice, and a frozen camera repeats it for longer.
		 * Real pictures are never identical, so the last answer still holds. The tracker
		 * is not told, and treats a long freeze as time when nobody was watching. */
		if (last_sound && fault == kNone && !begin_track && now == last_rules && job.image.bgra == previous) {
			last.frame = job.frame;
			std::lock_guard<std::mutex> lock(mutex);
			if (job.generation == generation) {
				known.push_back(last);
				if (known.size() > 256)
					known.pop_front();
			}
			recycle(std::move(job.image.bgra));
			continue;
		}

		const auto begin = std::chrono::steady_clock::now();
		SmallImage enlarged;
		const SmallImage *view = &job.image;
		Analysis a;
		a.frame = job.frame;
		bool sound = false;
		try {
			if (fault == kThrow)
				throw std::runtime_error("test fault");
			tracker.set_rules(now);
			{
				std::lock_guard<std::mutex> lock(question_mutex);
				if (question.stage == Stage::kAnswered) {
					tracker.report(question.check, question.match, question.good);
					question.stage = Stage::kIdle;
				}
			}
			if (job.image.width < kTinyWidth) {
				enlarged = enlarge(job.image);
				view = &enlarged;
			}
			const SmallImage small = smaller(*view, kAnalysisWidth);
			std::vector<Detection> faces = detector.detect(small);
			add_looks(small, faces);
			a = tracker.update(job.frame, job.time, job.width, job.height, faces);
			pace = (float)tracker.camera_pace();
			sound = true;
		} catch (...) {
			a.whole_frame = true; /* unsure, so hide everything */
			a.faces.clear();
		}
		milliseconds = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - begin).count();
		last = a;
		last_rules = now;
		last_sound = sound;
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (job.generation == generation) {
				known.push_back(std::move(a));
				if (known.size() > 256)
					known.pop_front();
			}
		}
		if (!sound) {
			recycle(std::move(job.image.bgra));
			continue;
		}

		/* The frame is on its way. Now spend a little longer on who is who, which
		 * takes effect from the next frame. */
		try {
			if (pictures && ++pictures_due >= 5) {
				pictures_due = 0;
				collect_pictures(tracker, *view);
			}
			if (enrollment.active()) {
				bool seen = false;
				for (const Tracker::Face &f : tracker.visible()) {
					if (f.track != enrollment.track())
						continue;
					seen = true;
					if (enrollment.wants(f.face, job.time)) {
						Quality quality;
						std::lock_guard<std::mutex> lock(recognizer_mutex);
						const Signature s = recognizer.signature(*view, f.face, quality);
						enrollment.add(s, quality);
					}
				}
				enrollment.tick(seen, job.time);
				if (enrollment.step() == Enrollment::kDone)
					Lock::instance().lock(enrollment.samples, remember);
				std::lock_guard<std::mutex> lock(mutex);
				if (!enroll_track && !enroll_cancel) {
					step = enrollment.step();
					samples = enrollment.count();
				}
			} else if (now.only_me) {
				Tracker::Check check;
				std::lock_guard<std::mutex> lock(question_mutex);
				if (question.stage == Stage::kIdle && tracker.next_check(check)) {
					question.check = check;
					question.image.width = view->width;
					question.image.height = view->height;
					question.image.scale = view->scale;
					question.image.bgra = buffer(view->bgra.size());
					std::copy(view->bgra.begin(), view->bgra.end(), question.image.bgra.begin());
					question.known = locked;
					question.stage = Stage::kAsked;
					asked.notify_one();
				}
			}
			me = tracker.me_found();
		} catch (...) {
			/* Nobody is cleared by a failed check. */
		}
		recycle(std::move(previous));
		previous = std::move(job.image.bgra);
	}
}

} // namespace blurry
