/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

/* Moves a real portrait around a made-up room and checks, frame by frame, that the
 * face is always covered. Usage: core-test <data folder> <portrait.png> */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <string>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>

#include "core/face-detector.h"
#include "core/tracker.h"

using namespace blurry;

static int failures = 0;

static void check(bool ok, const std::string &what)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
	if (!ok)
		failures++;
}

/* The Coverage setting; 1.6 is the default. */
static float coverage()
{
	static const char *set = getenv("BLURRY_COVERAGE");
	return set ? (float)atof(set) : 1.6f;
}

static bool covered(const Plan &plan, float x, float y)
{
	if (plan.whole_frame)
		return true;
	for (const Region &r : plan.regions)
		if (r.covers(x, y))
			return true;
	return false;
}

/* Share of the visible part of the face that is not covered. */
static float exposed(const Plan &plan, const Rect &face, int w, int h)
{
	int seen = 0, bare = 0;
	for (int i = 0; i <= 12; i++)
		for (int j = 0; j <= 12; j++) {
			const float x = face.x + face.w * i / 12, y = face.y + face.h * j / 12;
			/* The box corners are background, not face. */
			if (std::hypot(i / 6.0f - 1, j / 6.0f - 1) > 1.05f || x < 0 || y < 0 || x >= w || y >= h)
				continue;
			seen++;
			bare += !covered(plan, x, y);
		}
	return seen > 20 ? (float)bare / seen : 0;
}

struct Pose {
	float x = 0.5f, y = 0.45f; /* face centre, share of the picture */
	float size = 0.22f;        /* face height, share of the picture height */
	float angle = 0;
	bool visible = true;       /* false: turned away or covered by a hand */
	bool here = true;          /* false: not in the room */
};

struct Portrait {
	cv::Mat image;
	Rect face;
};

struct Result {
	int frames = 0, bare_frames = 0, whole_frames = 0, not_shown = 0;
	float worst = 0;
	double detect_ms = 0;
};

static cv::Mat draw(const Portrait &p, const Pose &pose, const Pose &before, int w, int h)
{
	cv::Mat room(h, w, CV_8UC3);
	for (int y = 0; y < h; y++)
		room.row(y).setTo(cv::Scalar(120 + 60 * y / h, 130 + 40 * y / h, 140));
	cv::rectangle(room, cv::Rect(w / 12, h / 10, w / 5, h / 4), cv::Scalar(60, 90, 150), cv::FILLED);
	if (!pose.here)
		return room;
	/* Average several positions to imitate motion blur. */
	const float travel = std::hypot((pose.x - before.x) * w, (pose.y - before.y) * h);
	const int steps = std::clamp((int)(travel * 0.5f / 3), 1, 8);
	cv::Mat sum = cv::Mat::zeros(h, w, CV_32FC3);
	for (int i = 0; i < steps; i++) {
		const float t = 0.5f * i / steps;
		const float k = pose.size * h / p.face.h;
		cv::Mat m = cv::getRotationMatrix2D(
			cv::Point2f(p.face.x + p.face.w / 2, p.face.y + p.face.h / 2), pose.angle, k);
		m.at<double>(0, 2) += (pose.x + (before.x - pose.x) * t) * w - (p.face.x + p.face.w / 2);
		m.at<double>(1, 2) += (pose.y + (before.y - pose.y) * t) * h - (p.face.y + p.face.h / 2);
		cv::Mat f = room.clone(), g;
		cv::warpAffine(p.image, f, m, f.size(), k < 0.7 ? cv::INTER_AREA : cv::INTER_LINEAR,
			       cv::BORDER_TRANSPARENT);
		f.convertTo(g, CV_32FC3);
		sum += g;
	}
	cv::Mat out;
	sum.convertTo(out, CV_8UC3, 1.0 / steps);
	if (!pose.visible)
		cv::ellipse(out, cv::Point((int)(pose.x * w), (int)(pose.y * h)),
			    cv::Size((int)(pose.size * h * 0.9f), (int)(pose.size * h * 1.05f)), 0, 0, 360,
			    cv::Scalar(40, 45, 60), cv::FILLED);
	return out;
}

/* Runs a scene like the filter does: results arrive late, some frames are never
 * analysed, and each frame is shown after the delay. */
static Result play(FaceDetector &detector, const Portrait &p, const std::string &scene, int w, int h, double seconds, int analyse_every,
		   const std::function<Pose(double)> &path)
{
	const bool tiny = w < kTinyWidth; /* ten pictures a second, each drawn three times */
	constexpr int kLate = 2;
	const int kDelay = tiny ? 6 : 3;
	constexpr double kFrame = 1.0 / 30;
	Tracker tracker;
	std::deque<Analysis> ready, known;
	std::vector<Pose> poses;
	Result r;
	const int total = (int)(seconds / kFrame);
	for (int i = 0; i < total; i++) {
		const int now = tiny ? i / 3 * 3 : i;
		const Pose pose = path(now * kFrame), before = path(std::max(0.0, (now - 1) * kFrame));
		poses.push_back(pose);
		if (tiny && i % 3) { /* the same picture again */
			Analysis again = ready.empty() ? known.back() : ready.back();
			again.frame = i + 1;
			ready.push_back(again);
		} else if (i % analyse_every == 0 || tiny) {
			/* Drawn straight at the size the detector gets, which is much quicker. */
			SmallImage small;
			small.width = std::min(w, kAnalysisWidth);
			small.height = h * small.width / w;
			small.scale = 1;
			/* Camera sizes of the same shape shrink to the same picture, so detect once
			 * and scale the result for each. */
			static std::map<std::string, std::pair<std::vector<Detection>, double>> done;
			const std::string key = scene + std::to_string(i) + "/" + std::to_string(small.width) + "x" +
						std::to_string(small.height);
			auto have = done.find(key);
			if (have == done.end()) {
				cv::Mat bgra;
				cv::cvtColor(draw(p, pose, before, small.width, small.height), bgra, cv::COLOR_BGR2BGRA);
				small.bgra.assign(bgra.data, bgra.data + bgra.total() * 4);
				const auto t0 = std::chrono::steady_clock::now();
				auto faces = detector.detect(enlarge(small));
				const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
				have = done.emplace(key, std::make_pair(std::move(faces), ms)).first;
			}
			auto found = have->second.first;
			r.detect_ms += have->second.second;
			const float k = (float)w / small.width;
			for (Detection &d : found) {
				d.box = {d.box.x * k, d.box.y * k, d.box.w * k, d.box.h * k};
				for (float &v : d.landmarks)
					v *= k;
			}
			ready.push_back(tracker.update(i + 1, i * kFrame + 1, w, h, found));
		}
		while (!ready.empty() && (int)ready.front().frame - 1 <= i - kLate + 1) {
			known.push_back(ready.front());
			ready.pop_front();
		}
		const int show = i - kDelay;
		if (show < 0)
			continue;
		Plan plan;
		if (!plan_frame(known, show + 1, coverage(), 50, plan)) {
			r.not_shown++;
			continue;
		}
		r.frames++;
		r.whole_frames += plan.whole_frame;
		const Pose &q = poses[show];
		if (!q.here)
			continue;
		const float fh = q.size * h, fw = fh * p.face.w / p.face.h;
		const float bare = exposed(plan, {q.x * w - fw / 2, q.y * h - fh / 2, fw, fh}, w, h);
		r.bare_frames += bare > 0;
		r.worst = std::max(r.worst, bare);
	}
	r.detect_ms /= std::max(1, total / analyse_every);
	return r;
}

static void test_rules()
{
	const Detection face{{600, 300, 100, 130}, 0.9f, {}};
	Tracker t;
	check(t.update(1, 1.0, 1280, 720, {}).whole_frame, "whole frame is hidden before anyone is found");
	Analysis a;
	uint64_t id = 2;
	double now = 1.0;
	for (int i = 0; i < 10; i++)
		a = t.update(id++, now += 0.033, 1280, 720, {face});
	check(!a.whole_frame && a.faces.size() == 1, "only the face is hidden once it is found");
	for (int i = 0; i < 40; i++)
		a = t.update(id++, now += 0.033, 1280, 720, {});
	check(!a.whole_frame && a.faces.size() == 1 && a.faces[0].box.w > 130, "cover stays and grows when a face is lost");
	for (int i = 0; i < 10; i++)
		a = t.update(id++, now += 0.033, 1280, 720, {});
	check(a.whole_frame, "whole frame is hidden after 1.5 s");
	a = t.update(id++, now += 0.033, 1280, 720, {{{300, 300, 60, 80}, 0.5f, {}}});
	check(a.whole_frame, "one doubtful detection does not end that");
	for (int i = 0; i < 6; i++)
		a = t.update(id++, now += 0.033, 1280, 720, {face});
	check(!a.whole_frame, "it ends when a face is properly found again");
	for (int i = 0; i < 30; i++)
		a = t.update(id++, now += 0.033, 1280, 720, {{{600.0f + i * 23, 300, 100, 130}, 0.9f, {}}});
	for (int i = 0; i < 60; i++)
		a = t.update(id++, now += 0.033, 1280, 720, {});
	check(!a.whole_frame && a.faces.empty(), "walking out of the side is not treated as lost");

	const auto at = [](float x) { return Detection{{x, 300, 100, 130}, 0.9f, {}}; };
	const auto run = [&](int frames, std::vector<Detection> seen) {
		for (int i = 0; i < frames; i++)
			a = t.update(id++, now += 0.033, 1280, 720, seen);
	};
	t.reset();
	run(20, {at(200)});
	run(90, {at(600)});
	check(!a.whole_frame, "a face that jumped is not also counted as lost");
	t.reset();
	run(20, {at(200)});
	now += 0.8;
	run(90, {at(400)});
	check(!a.whole_frame, "moving during a stall is not counted as lost");
	t.reset();
	run(20, {at(200), at(900)});
	run(90, {at(900)});
	check(a.whole_frame, "one of two people vanishing hides the whole frame");
	run(10, {at(210), at(900)});
	check(!a.whole_frame, "it ends when they are found again");

	std::deque<Analysis> known;
	Plan plan;
	check(!plan_frame(known, 1, 1.6f, 50, plan), "a frame with no analysis is not shown");
	Analysis one{10, false, {{1, {100, 100, 50, 60}, 50}}}, two{12, false, {{1, {200, 100, 50, 60}, 50}, {2, {400, 100, 50, 60}, 50}}};
	known = {one, two};
	check(plan_frame(known, 11, 1.6f, 50, plan) && covered(plan, 110, 130) && covered(plan, 240, 130),
	      "a skipped frame covers both the place before and the place after");
	check(covered(plan, 425, 130), "a face found later is covered early");
	check(!plan_frame(known, 13, 1.6f, 50, plan), "a frame newer than every analysis is not shown");
	check(plan_frame(known, 9, 1.6f, 50, plan) && plan.whole_frame, "a frame before the first analysis is fully hidden");
}

int main(int argc, char **argv)
{
	if (argc < 3)
		return 2;
	cv::setNumThreads(1);
	test_rules();

	FaceDetector detector;
	std::string error;
	check(!detector.load(std::string(argv[1]) + "/pixelate.effect", error), "a damaged model is refused");
	check(!detector.load("nowhere.onnx", error), "a missing model is refused");
	check(detector.load(std::string(argv[1]) + "/models/face_detection_yunet_2023mar.onnx", error), "model loads");

	Portrait p;
	p.image = cv::imread(argv[2], cv::IMREAD_COLOR);
	SmallImage whole;
	cv::Mat bgra;
	cv::cvtColor(p.image, bgra, cv::COLOR_BGR2BGRA);
	whole.width = bgra.cols;
	whole.height = bgra.rows;
	whole.bgra.assign(bgra.data, bgra.data + bgra.total() * 4);
	auto found = detector.detect(whole);
	std::sort(found.begin(), found.end(), [](auto &a, auto &b) { return a.score > b.score; });
	check(!found.empty(), "the portrait's face is found");
	if (found.empty())
		return 1;
	p.face = found[0].box;
	printf("      portrait face %.0f,%.0f %.0fx%.0f score %.2f\n", p.face.x, p.face.y, p.face.w, p.face.h, found[0].score);

	if (argc > 3 && std::string(argv[3]) == "speed") {
		for (int threads : {1, 2, 4})
			for (int width : {640, 480, 320}) {
				cv::setNumThreads(threads);
				SmallImage small;
				small.width = width;
				small.height = width * 9 / 16;
				cv::Mat bgra2;
				cv::cvtColor(draw(p, {}, {}, small.width, small.height), bgra2, cv::COLOR_BGR2BGRA);
				small.bgra.assign(bgra2.data, bgra2.data + bgra2.total() * 4);
				for (int i = 0; i < 5; i++)
					detector.detect(small);
				const auto t0 = std::chrono::steady_clock::now();
				for (int i = 0; i < 60; i++)
					detector.detect(small);
				printf("%d threads, %d wide: %.1f ms\n", threads, width,
				       std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 60);
			}
		return 0;
	}

	constexpr float kTau = 6.2831853f;
	struct Scene {
		const char *name;
		double seconds;
		std::function<Pose(double)> path;
	};
	const Scene scenes[] = {
		{"talking and swaying", 5, [](double t) {
			 Pose q; q.x += 0.05f * std::sin((float)t * 2); q.y += 0.02f * std::sin((float)t * 5);
			 q.angle = 12 * std::sin((float)t * 1.5f); return q; }},
		{"fast head movement", 5, [](double t) {
			 Pose q; q.x += 0.22f * std::sin((float)t * kTau * 0.9f); q.y += 0.06f * std::sin((float)t * kTau * 1.3f); return q; }},
		{"sudden jumps", 5, [](double t) {
			 Pose q; const float s = std::sin((float)t * kTau * 0.5f); q.x += 0.25f * std::clamp(s * 6, -1.0f, 1.0f); return q; }},
		{"leaning in close and back", 6, [](double t) {
			 Pose q; q.size = 0.25f + 0.6f * (0.5f - 0.5f * std::cos((float)t * kTau / 3)); q.y = 0.5f; return q; }},
		{"sitting far away", 4, [](double t) {
			 Pose q; q.size = 0.11f; q.x += 0.1f * std::sin((float)t * 2); return q; }},
		{"turning away for 4 s, then back", 9, [](double t) {
			 Pose q; q.visible = t < 2 || t > 6; q.x += 0.04f * std::sin((float)t * 1.5f); return q; }},
		{"hand over face while moving", 7, [](double t) {
			 Pose q; q.visible = std::fmod(t, 2.0) < 1.3; q.x += 0.12f * std::sin((float)t * 2); return q; }},
		{"leaving and coming back", 9, [](double t) {
			 Pose q; const float s = (float)t;
			 q.x = s < 2 ? 0.5f : s < 4 ? 0.5f + (s - 2) * 0.4f : s < 6 ? 1.3f : std::max(0.5f, 1.3f - (s - 6) * 0.45f);
			 q.here = q.x < 1.25f; return q; }},
	};
	setvbuf(stdout, nullptr, _IONBF, 0);
	if (argc > 4 && std::string(argv[3]) == "clip") { /* a stand-in recording for clip-check */
		cv::VideoWriter video(argv[4], cv::CAP_MSMF, cv::VideoWriter::fourcc('H', '2', '6', '4'), 30, cv::Size(1280, 720));
		for (int i = 0; i < 150; i++)
			video.write(draw(p, scenes[1].path(i / 30.0), scenes[1].path(std::max(0, i - 1) / 30.0), 1280, 720));
		return video.isOpened() ? 0 : 1;
	}
	const int sizes[][2] = {{320, 240}, {640, 480}, {1280, 720}, {1920, 1080}, {3840, 2160}, {160, 120}};
	/* 0: 320x240, 1: 640x480, 2: every widescreen size, 3: 160x120. One process each, side by side. */
	const int only = argc > 3 ? atoi(argv[3]) : -1;
	for (int s = 0; s < 6; s++) {
		if (only >= 0 && (s == 5 ? 3 : std::min(s, 2)) != only)
			continue;
		for (const Scene &scene : scenes)
			for (int every : {1, 2}) {
				if (s == 5 && every == 2)
					continue;
				const Result r = play(detector, p, scene.name, sizes[s][0], sizes[s][1], scene.seconds, every, scene.path);
				char line[200];
				snprintf(line, sizeof(line),
					 "%dx%d %s, every %d: %d of %d frames exposed (worst %.0f%%), whole frame %d, held %d, %.1f ms",
					 sizes[s][0], sizes[s][1], scene.name, every, r.bare_frames, r.frames, r.worst * 100,
					 r.whole_frames, r.not_shown, r.detect_ms);
				check(r.bare_frames == 0, line);
			}
	}
	printf("%d failed\n", failures);
	return failures ? 1 : 0;
}
