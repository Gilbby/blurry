/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

/* Checks that one person stays hidden while guests become clear.
 * people-test <data folder> <people folder> rules
 * people-test <data folder> <people folder> scene <number> <width> <height>
 * people-test <data folder> <people folder> measure [face widths]
 * Portraits are named person-letter. */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <fstream>
#include <functional>
#include <string>
#include <map>
#include <numeric>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>

#include "core/enrollment.h"
#include "core/face-recognizer.h"
#include "core/lock.h"
#include "core/tracker.h"

using namespace blurry;

struct Sample {
	std::string person, name;
	Signature s;
	Quality q;
	bool found = false;
};

static int measure(FaceDetector &detector, FaceRecognizer &recognizer, const std::string &folder, const std::vector<float> &widths)
{
	std::vector<cv::String> files;
	cv::glob(folder + "/*.*", files);
	double ms = 0;
	int timed = 0;
	auto sample = [&](const cv::Mat &picture, float width, int blur, float angle) {
		Sample out;
		SmallImage im;
		auto fill = [&](const cv::Mat &m) {
			cv::Mat bgra;
			cv::cvtColor(m, bgra, cv::COLOR_BGR2BGRA);
			im.width = bgra.cols;
			im.height = bgra.rows;
			im.bgra.assign(bgra.data, bgra.data + bgra.total() * 4);
		};
		auto biggest = [](const std::vector<Detection> &f) {
			Detection best;
			for (const Detection &d : f)
				if (d.score > best.score) /* the largest may be a helmet */
					best = d;
			return best;
		};
		cv::Mat m = picture;
		if (m.cols > 640)
			cv::resize(m, m, cv::Size(640, m.rows * 640 / m.cols), 0, 0, cv::INTER_AREA);
		fill(m);
		const Detection first = biggest(detector.detect(im));
		if (first.score <= 0)
			return out;
		cv::Mat t = cv::getRotationMatrix2D(cv::Point2f(first.box.x + first.box.w / 2, first.box.y + first.box.h / 2), angle,
						    width / first.box.w);
		t.at<double>(0, 2) += 240 - first.box.x - first.box.w / 2;
		t.at<double>(1, 2) += 180 - first.box.y - first.box.h / 2;
		cv::Mat view;
		cv::warpAffine(m, view, t, cv::Size(480, 360), cv::INTER_AREA);
		if (blur)
			cv::blur(view, view, cv::Size(blur, 1));
		fill(view);
		const Detection face = biggest(detector.detect(im));
		if (face.score <= 0)
			return out;
		const auto t0 = std::chrono::steady_clock::now();
		out.s = recognizer.signature(im, face, out.q);
		ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		timed++;
		out.found = true;
		return out;
	};

	std::vector<Sample> enrolled;
	for (const auto &f : files) {
		const std::string base = f.substr(f.find_last_of("/\\") + 1);
		Sample s = sample(cv::imread(f), 110, 0, 0);
		s.name = base.substr(0, base.find('.'));
		s.person = base.substr(0, base.find('-'));
		printf("%-12s %s sharp %.0f turn %.2f bright %.0f\n", s.name.c_str(), s.found ? "found" : "NOT FOUND", s.q.sharpness,
		       s.q.turn, s.q.brightness);
		enrolled.push_back(s);
	}
	printf("\n%5s %4s %5s | %-28s | %-28s | good\n", "width", "blur", "angle", "same person (other photo)", "different people");
	for (float width : widths)
		for (int blur : {0, (int)(width / 12), (int)(width / 6)})
			for (float angle : {0.0f, 20.0f}) {
				float same_low = 9, same_sum = 0, other_high = -9, other_sum = 0, sharp = 0;
				int same = 0, other = 0, good = 0, all = 0;
				for (size_t i = 0; i < files.size(); i++) {
					const Sample s = sample(cv::imread(files[i]), width, blur, angle);
					if (!s.found)
						continue;
					all++;
					good += s.q.good();
					sharp += s.q.sharpness;
					for (size_t j = 0; j < files.size(); j++) {
						if (i == j || !enrolled[j].found)
							continue;
						const float v = similarity(s.s, enrolled[j].s);
						if (enrolled[i].person == enrolled[j].person) {
							same_low = std::min(same_low, v);
							same_sum += v;
							same++;
						} else {
							other_high = std::max(other_high, v);
							other_sum += v;
							other++;
						}
					}
				}
				printf("%5.0f %4d %5.0f | lowest %.2f average %.2f (%2d) | highest %.2f average %.2f (%2d) | %d of %d, sharp %.0f\n",
				       width, blur, angle, same_low, same_sum / std::max(1, same), same, other_high,
				       other_sum / std::max(1, other), other, good, all, sharp / std::max(1, all));
			}
	printf("\nrecognition takes %.1f ms\n", ms / std::max(1, timed));
	return 0;
}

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

struct Portrait {
	cv::Mat image;
	Detection face;
};

struct Pose {
	float x = 0.5f, y = 0.45f, size = 0.26f; /* centre and height of the face, shares of the picture */
	float angle = 0;
	bool turned = false;  /* head turned right away */
	bool glasses = false; /* dark glasses */
};

struct Actor {
	const char *portrait;
	std::function<Pose(double)> path;
};

static SmallImage to_small(const cv::Mat &bgr, float scale)
{
	SmallImage s;
	s.width = bgr.cols;
	s.height = bgr.rows;
	s.scale = scale;
	cv::Mat bgra;
	cv::cvtColor(bgr, bgra, cv::COLOR_BGR2BGRA);
	s.bgra.assign(bgra.data, bgra.data + bgra.total() * 4);
	return s;
}

static Portrait open_portrait(FaceDetector &detector, const std::string &path)
{
	Portrait p;
	p.image = cv::imread(path);
	if (p.image.cols > 640)
		cv::resize(p.image, p.image, cv::Size(640, p.image.rows * 640 / p.image.cols), 0, 0, cv::INTER_AREA);
	for (const Detection &d : detector.detect(to_small(p.image, 1)))
		if (d.score > p.face.score) /* the largest may be a helmet */
			p.face = d;
	return p;
}

static void put(cv::Mat &room, const Portrait &p, const Pose &pose)
{
	const Rect &f = p.face.box;
	const float k = pose.size * room.rows / f.h, cx = pose.x * room.cols, cy = pose.y * room.rows;
	cv::Mat source = p.image;
	if (pose.glasses) {
		source = p.image.clone();
		const float *l = p.face.landmarks;
		for (int i = 0; i < 2; i++)
			cv::ellipse(source, cv::Point((int)l[i * 2], (int)l[i * 2 + 1]), cv::Size((int)(f.w * 0.21f), (int)(f.w * 0.17f)), 0, 0,
				    360, cv::Scalar(18, 16, 15), cv::FILLED, cv::LINE_AA);
	}
	/* Only the area around the person has to be redrawn. */
	const cv::Rect area = cv::Rect((int)(cx - f.w * k * 1.3f), (int)(cy - f.h * k * 1.3f), (int)(f.w * k * 2.6f), (int)(f.h * k * 2.6f)) &
			      cv::Rect(0, 0, room.cols, room.rows);
	if (area.width < 2 || area.height < 2)
		return;
	cv::Mat m = cv::getRotationMatrix2D(cv::Point2f(f.x + f.w / 2, f.y + f.h / 2), pose.angle, k);
	m.at<double>(0, 2) += cx - (f.x + f.w / 2) - area.x;
	m.at<double>(1, 2) += cy - (f.y + f.h / 2) - area.y;
	cv::Mat person, mask = cv::Mat::zeros(area.size(), CV_8U);
	cv::warpAffine(source, person, m, area.size(), k < 0.7f ? cv::INTER_AREA : cv::INTER_LINEAR, cv::BORDER_REPLICATE);
	cv::ellipse(mask, cv::Point((int)(cx - area.x), (int)(cy - area.y)), cv::Size((int)(f.w * k * 0.95f), (int)(f.h * k * 0.95f)), 0, 0, 360,
		    cv::Scalar(255), cv::FILLED);
	if (pose.turned)
		person.setTo(cv::Scalar(35, 40, 55));
	person.copyTo(room(area), mask);
}

/* Share of the visible part of a face that is not covered, or -1 if it is not in view. */
static float bare_share(const Plan &plan, const Rect &face, int w, int h)
{
	int seen = 0, bare = 0;
	for (int i = 0; i <= 12; i++)
		for (int j = 0; j <= 12; j++) {
			const float x = face.x + face.w * i / 12, y = face.y + face.h * j / 12;
			if (std::hypot(i / 6.0f - 1, j / 6.0f - 1) > 1.05f || x < 0 || y < 0 || x >= w || y >= h)
				continue;
			seen++;
			bare += !covered(plan, x, y);
		}
	return seen > 20 ? (float)bare / seen : -1;
}

struct Scene {
	const char *name;
	double seconds;
	double light;           /* 1 is normal */
	double from, to;        /* when guests are expected to be clear */
	float least;            /* the share of that time they must be */
	std::vector<Actor> cast; /* the first is me */
};

static float ramp(double t, double from, double to, float a, float b)
{
	const float k = (float)std::clamp((t - from) / (to - from), 0.0, 1.0);
	return a + (b - a) * k;
}

static Pose at(float x, double t, float phase = 0)
{
	Pose p;
	p.x = x + 0.01f * std::sin((float)t * 2 + phase);
	p.y += 0.01f * std::sin((float)t * 3 + phase);
	p.angle = 5 * std::sin((float)t * 1.3f + phase);
	return p;
}

/* How well faces can be told apart in a 160x120 picture, by how sharp they are. Judged by the
 * rule that clears a guest: the average of five looks. */
static int measure_tiny(FaceDetector &detector, FaceRecognizer &recognizer, const std::string &folder, float width)
{
	std::vector<cv::String> files;
	cv::glob(folder + "/*.*", files);
	std::vector<Portrait> all;
	std::vector<std::string> who;
	for (const auto &f : files) {
		all.push_back(open_portrait(detector, f));
		const std::string base = f.substr(f.find_last_of("/\\") + 1);
		who.push_back(base.substr(0, base.find('-')));
	}
	cv::RNG random(5);
	auto look = [&](const Portrait &p, float w, float angle, int blur, int noise, Signature &s, Quality &q) {
		cv::Mat room(120, 160, CV_8UC3, cv::Scalar(120, 130, 140)), grain(120, 160, CV_16SC3), sum;
		Pose pose;
		pose.x = 0.5f + (float)random.uniform(-0.02, 0.02);
		pose.y = 0.5f + (float)random.uniform(-0.02, 0.02);
		pose.size = w / p.face.box.w * p.face.box.h / 120;
		pose.angle = angle;
		put(room, p, pose);
		if (blur > 1)
			cv::blur(room, room, cv::Size(blur, 1));
		random.fill(grain, cv::RNG::NORMAL, 0, noise);
		room.convertTo(sum, CV_16SC3);
		sum += grain;
		sum.convertTo(room, CV_8UC3);
		const SmallImage im = enlarge(to_small(room, 1));
		Detection best;
		for (const Detection &d : detector.detect(im))
			if (d.score > best.score)
				best = d;
		if (best.score < 0.5f)
			return false;
		s = recognizer.signature(im, best, q);
		return true;
	};
	/* Learned close to the same camera, as in the lock window. */
	std::vector<std::vector<Signature>> known;
	for (const Portrait &p : all) {
		std::vector<Signature> mine;
		for (float angle : {-8.0f, 0.0f, 8.0f}) {
			Signature s;
			Quality q;
			if (look(p, 44, angle, 0, 3, s, q))
				mine.push_back(s);
		}
		known.push_back(mine);
	}
	struct Bin {
		int me = 0, wrong = 0, guests = 0, clear = 0;
		float low = 9;
	};
	std::map<int, Bin> bins; /* by sharpness, in steps of 5 */
	for (size_t i = 0; i < all.size(); i++)
		for (float angle : {-20.0f, 0.0f, 20.0f})
			for (int blur : {0, 2, 3, 4, 6})
				for (int noise : {1, 6}) {
					std::vector<Signature> looks;
					float sharp = 0;
					for (int n = 0; n < 5; n++) {
						Signature s;
						Quality q;
						if (!look(all[i], width, angle, blur, noise, s, q))
							break;
						sharp += q.sharpness / 5;
						q.sharpness = 99; /* judge everything else */
						if (q.good())
							looks.push_back(s);
					}
					if (looks.size() < 5)
						continue;
					Bin &bin = bins[std::min(60, (int)(sharp / 5) * 5)];
					for (size_t j = 0; j < all.size(); j++) {
						if (i == j)
							continue;
						const float mean = std::accumulate(looks.begin(), looks.end(), 0.0f, [&](float a, const Signature &s) {
							return a + best_match(known[j], s) / looks.size();
						});
						if (who[i] == who[j]) {
							bin.me++;
							bin.wrong += mean < Tracker::kGuestAverage;
							bin.low = std::min(bin.low, mean);
						} else {
							bin.guests++;
							bin.clear += mean < Tracker::kGuestAverage;
						}
					}
				}
	for (const auto &b : bins)
		printf("width %2.0f sharpness %2d+: me %2d, lowest %.2f, wrongly cleared %d | guests cleared %d of %d\n", width, b.first,
		       b.second.me, b.second.me ? b.second.low : 0, b.second.wrong, b.second.clear, b.second.guests);
	return 0;
}

static std::vector<Scene> scenes()
{
	return {
		{"talking with one guest", 8, 1, 3, 8, 0.9f,
		 {{"collins-a", [](double t) { return at(0.3f, t); }}, {"ochoa-a", [](double t) { return at(0.7f, t, 1); }}}},
		{"crossing and swapping seats", 14, 1, 11, 14, 0.8f,
		 {{"bluford-b", [](double t) { return at(ramp(t, 4, 5, 0.25f, 0.75f) + ramp(t, 7, 7.7, 0, -0.5f), t); }},
		  {"ride-a", [](double t) { return at(ramp(t, 4, 5, 0.75f, 0.25f) + ramp(t, 7, 7.7, 0, 0.5f), t, 1); }}}},
		/* These two look alike to the model, so the guest may stay hidden. */
		{"crossing a lookalike", 14, 1, 14, 14, 0,
		 {{"collins-a", [](double t) { return at(ramp(t, 4, 5, 0.25f, 0.75f) + ramp(t, 7, 7.7, 0, -0.5f), t); }},
		  {"ride-a", [](double t) { return at(ramp(t, 4, 5, 0.75f, 0.25f) + ramp(t, 7, 7.7, 0, 0.5f), t, 1); }}}},
		{"three guests", 9, 1, 5, 9, 0.8f,
		 {{"bluford-b", [](double t) { return at(0.36f, t); }}, {"williams-a", [](double t) { return at(0.13f, t, 1); }},
		  {"hadfield-a", [](double t) { return at(0.62f, t, 2); }}, {"jemison-a", [](double t) { return at(0.87f, t, 3); }}}},
		{"I leave and come back", 14, 1, 3, 9, 0.8f,
		 {{"collins-a", [](double t) { return at(ramp(t, 4, 5.2, 0.3f, -0.2f) + ramp(t, 9, 10.2, 0, 0.5f), t); }},
		  {"ochoa-a", [](double t) { return at(0.7f, t, 1); }}}},
		{"I turn away for 4 s", 12, 1, 10, 12, 0.7f,
		 {{"bluford-b", [](double t) { Pose p = at(0.3f, t); p.turned = t > 4 && t < 8; return p; }},
		  {"jemison-a", [](double t) { return at(0.7f, t, 1); }}}},
		{"I come back in dark glasses", 15, 1, 3, 4, 0.8f,
		 {{"collins-a", [](double t) { Pose p = at(ramp(t, 4, 5.2, 0.3f, -0.2f) + ramp(t, 7, 8.2, 0, 0.5f), t); p.glasses = t > 6; return p; }},
		  {"williams-a", [](double t) { return at(0.7f, t, 1); }}}},
		{"a guest joins and leaves", 12, 1, 6, 9, 0.8f,
		 {{"collins-a", [](double t) { return at(0.35f, t); }},
		  {"hadfield-a", [](double t) { return at(ramp(t, 3, 4, 1.3f, 0.75f) + ramp(t, 9, 10, 0, 0.6f), t, 1); }}}},
		{"dim room", 8, 0.45, 9, 9, 0,
		 {{"collins-a", [](double t) { return at(0.3f, t); }}, {"ride-a", [](double t) { return at(0.7f, t, 1); }}}},
		{"I move about quickly behind a guest", 12, 1, 10, 12, 0.6f,
		 {{"bluford-b", [](double t) { return at(t < 9 ? 0.5f + 0.38f * std::cos((float)t * 2.2f) : 0.2f, t); }},
		  {"williams-a", [](double t) { return at(0.6f, t, 1); }}}},
		/* The one-face-in-view case where a mistake would be worst. */
		{"I leave and the guest takes my seat", 14, 1, 9, 14, 0.5f,
		 {{"collins-a", [](double t) { return at(ramp(t, 3, 4.2, 0.35f, -0.2f), t); }},
		  {"ochoa-a", [](double t) { return at(ramp(t, 5, 6, 0.75f, 0.35f), t, 1); }}}},
	};
}

/* What a person would learn from the lock window: the other photo of them, in a few poses. */
static std::vector<Signature> learn(FaceDetector &detector, FaceRecognizer &recognizer, const Portrait &p, bool tiny = false)
{
	std::vector<Signature> out;
	for (float size : tiny ? std::vector<float>{0.5f, 0.4f} : std::vector<float>{0.3f, 0.22f})
		for (float angle : {-10.0f, -5.0f, 0.0f, 5.0f, 10.0f}) {
			cv::Mat room(tiny ? 120 : 360, tiny ? 160 : 480, CV_8UC3, cv::Scalar(120, 130, 140));
			Pose pose;
			pose.y = 0.5f;
			pose.size = size;
			pose.angle = angle;
			put(room, p, pose);
			const SmallImage im = enlarge(to_small(room, 1));
			Quality q;
			for (const Detection &d : detector.detect(im))
				if (d.score > 0.7f)
					out.push_back(recognizer.signature(im, d, q));
		}
	return out;
}

/* Results arrive late and only every second frame is analysed, as in the filter. */
static void play(FaceDetector &detector, FaceRecognizer &recognizer, const std::string &folder, Scene scene, int w, int h, float zoom)
{
	/* Tiny cameras are slow: ten pictures a second, each drawn three times. */
	const bool tiny = w < kTinyWidth;
	const int every = tiny ? 3 : 2;
	if (zoom != 1)
		for (Actor &a : scene.cast)
			a.path = [path = a.path, zoom](double t) { Pose p = path(t); p.size *= zoom; return p; };
	const std::string name = std::string(scene.name) + (zoom != 1 ? ", closer" : "");
	constexpr int kLate = 2;
	const int kDelay = tiny ? 6 : 3;
	constexpr double kFrame = 1.0 / 30;
	std::vector<Portrait> cast;
	for (const Actor &a : scene.cast)
		cast.push_back(open_portrait(detector, folder + "/" + a.portrait + (std::string(a.portrait) == "collins-a" ? ".png" : ".jpg")));
	const std::string me = scene.cast[0].portrait;
	const std::string other = me == "collins-a" ? "collins-b" : "bluford-a";
	const std::vector<Signature> known_me = learn(detector, recognizer, open_portrait(detector, folder + "/" + other + ".jpg"), tiny);

	Tracker tracker;
	tracker.set_rules({true, false});
	std::deque<Analysis> ready, known;
	cv::RNG random(7);
	int frames = 0, exposed = 0, whole = 0, wanted = 0, clear = 0;
	float worst = 0, my_low = 1, guest_high = -1, guest_sum = 0;
	int guest_checks = 0;
	float alike = -1;
	double first_bare = -1;
	const int detail = std::min(w, 1280);
	const float k = (float)w / detail;
	const int total = (int)(scene.seconds / kFrame);
	for (int i = 0; i < total; i++) {
		if (tiny && i % every && !ready.empty()) { /* the same picture again */
			Analysis again = ready.back();
			again.frame = i + 1;
			ready.push_back(again);
		} else if (tiny && i % every) {
			Analysis again = known.back();
			again.frame = i + 1;
			ready.push_back(again);
		}
		if (i % every == 0) {
			const double t = i * kFrame;
			cv::Mat room(h * detail / w, detail, CV_8UC3);
			for (int y = 0; y < room.rows; y++)
				room.row(y).setTo(cv::Scalar(120 + 60 * y / room.rows, 130 + 40 * y / room.rows, 140));
			for (size_t c = cast.size(); c-- > 0;)
				put(room, cast[c], scene.cast[c].path(t));
			if (scene.light < 1 || tiny) {
				cv::Mat grain(room.size(), CV_16SC3), dark;
				random.fill(grain, cv::RNG::NORMAL, 0, 7);
				room.convertTo(dark, CV_16SC3, scene.light);
				dark += grain;
				dark.convertTo(room, CV_8UC3);
			}
			const SmallImage image = enlarge(to_small(room, k));
			cv::Mat small;
			const int sw = std::min(detail, kAnalysisWidth);
			cv::resize(room, small, cv::Size(sw, room.rows * sw / detail), 0, 0, cv::INTER_AREA);
			const SmallImage seen = enlarge(to_small(small, (float)w / sw));
			std::vector<Detection> faces = detector.detect(seen);
			add_looks(seen, faces);
			for (size_t f = 0; f < faces.size(); f++) /* for the report: how alike two people look */
				for (size_t g = f + 1; g < faces.size(); g++)
					alike = std::max(alike, same_look(faces[f], faces[g]));
			Analysis a = tracker.update(i + 1, t + 1, w, h, faces);
			ready.push_back(a);
			Tracker::Check asked;
			if (tracker.next_check(asked)) {
				const Detection *face = &asked.face;
				Quality q;
				float match = 0;
				bool good = false;
				try {
					match = best_match(known_me, recognizer.signature(image, *face, q));
					good = q.good();
				} catch (...) {
				}
				/* Who is it really? For the report only. */
				const Pose mine = scene.cast[0].path(t);
				const bool is_me = std::fabs(face->box.x + face->box.w / 2 - mine.x * w) < face->box.w / 2;
				if (good && is_me)
					my_low = std::min(my_low, match);
				else if (good) {
					guest_high = std::max(guest_high, match);
					guest_sum += match;
					guest_checks++;
				}
				tracker.report(asked, match, good);
			}
		}
		while (!ready.empty() && (int)ready.front().frame - 1 <= i - kLate + 1) {
			known.push_back(ready.front());
			ready.pop_front();
		}
		const int show = i - kDelay;
		Plan plan;
		if (show < 0 || !plan_frame(known, show + 1, coverage(), 50, plan))
			continue;
		frames++;
		whole += plan.whole_frame;
		const double t = (tiny ? show / every * every : show) * kFrame;
		auto bare_of = [&](size_t c) {
			const Pose q = scene.cast[c].path(t);
			const float fh = q.size * h, fw = fh * cast[c].face.box.w / cast[c].face.box.h;
			return bare_share(plan, {q.x * w - fw / 2, q.y * h - fh / 2, fw, fh}, w, h);
		};
		const float mine = bare_of(0);
		if (mine > 0) {
			exposed++;
			worst = std::max(worst, mine);
			if (first_bare < 0)
				first_bare = t;
		}
		if (t >= scene.from && t < scene.to)
			for (size_t c = 1; c < cast.size(); c++) {
				const float bare = bare_of(c);
				wanted += bare >= 0;
				clear += bare > 0.9f;
			}
	}
	printf("      %dx%d %s: least alike to oneself %.2f, most alike to someone else %.2f\n", w, h, name.c_str(), tracker.lowest_look, alike);
	const float share = wanted ? (float)clear / wanted : 0;
	char line[300];
	snprintf(line, sizeof(line), "%dx%d %s: I am exposed in %d of %d frames (worst %.0f%%, first at %.1f s), whole frame %d", w, h,
		 name.c_str(), exposed, frames, worst * 100, first_bare, whole);
	check(exposed == 0, line);
	snprintf(line, sizeof(line), "%dx%d %s: guests clear %.0f%% of the expected time; my lowest match %.2f, guests' highest %.2f, average %.2f", w, h,
		 name.c_str(), share * 100, my_low, guest_high, guest_sum / std::max(1, guest_checks));
	/* Small pictures may leave guests hidden, never me exposed. */
	if ((w >= 640 || zoom > 1) && scene.to > scene.from)
		check(share >= scene.least, line);
	else
		printf("      %s\n", line);
}

/* Follows two faces with made-up similarity scores. */
struct Stage {
	Tracker t;
	uint64_t id = 1;
	double now = 1;
	Analysis a;
	Stage(bool keep = false) { t.set_rules({true, keep}); }
	void run(double seconds, const std::vector<std::pair<Rect, float>> &faces, bool good = true)
	{
		for (double end = now + seconds; now < end;) {
			std::vector<Detection> found;
			for (const auto &f : faces)
				found.push_back({f.first, 0.9f, {}});
			a = t.update(id++, now += 1.0 / 30, 1280, 720, found);
			Tracker::Check asked;
			if (t.next_check(asked))
				for (const auto &f : faces)
					if (f.first.x == asked.face.box.x) {
						t.report(asked, f.second, good);
						break;
					}
		}
	}
	bool hides(float x) const
	{
		if (a.whole_frame)
			return true;
		return std::any_of(a.faces.begin(), a.faces.end(), [&](const TrackedFace &f) { return x > f.box.x && x < f.box.x + f.box.w; });
	}
};

static void test_rules(const std::string &data)
{
	const Rect left{300, 250, 120, 150}, right{800, 250, 120, 150}, middle{560, 250, 120, 150};
	{
		Stage s;
		s.run(3, {{right, 0.1f}});
		check(s.a.whole_frame, "locked: everything is hidden until I am found, even with a guest there");
		s.run(3, {{left, 0.8f}, {right, 0.1f}});
		check(!s.a.whole_frame && s.hides(360) && !s.hides(860), "I am hidden and the guest is clear");
		s.run(1, {{left, 0.8f}, {right, 0.4f}});
		check(s.hides(860), "an unsure match hides a guest again");
		s.run(2, {{left, 0.8f}, {right, 0.1f}});
		check(!s.hides(860), "and clear non-matches show them again");
		s.run(4, {{left, 0.05f}, {right, 0.1f}});
		check(s.hides(360), "I stay hidden when I stop looking like myself");
		s.run(1.2, {{right, 0.1f}});
		check(!s.a.whole_frame && s.hides(360), "my last place stays covered at first when I vanish");
		s.run(1, {{right, 0.1f}});
		check(s.a.whole_frame, "then everything is hidden");
		s.run(5, {{right, 0.1f}});
		check(s.a.whole_frame, "and stays hidden while I am missing");
		s.run(1, {{left, 0.8f}, {right, 0.1f}});
		check(!s.a.whole_frame && s.hides(360), "it ends when I am found");
	}
	{
		Stage s;
		s.run(3, {{left, 0.8f}, {right, 0.1f}}, false);
		check(s.hides(860), "poor pictures never make anyone clear");
		s.run(2, {{left, 0.8f}, {right, 0.29f}});
		check(s.hides(860), "nor do scores just under the limit");
	}
	{
		Stage s(true);
		s.run(3, {{left, 0.8f}, {right, 0.1f}});
		s.run(6, {{right, 0.1f}});
		check(!s.a.whole_frame && s.hides(360) && !s.hides(860), "Keep the last area covers only my last place");
	}
	{
		Stage s;
		s.run(3, {{left, 0.8f}, {right, 0.1f}});
		s.run(0.3, {{left, 0.8f}, {{400, 250, 120, 150}, 0.1f}});
		check(s.hides(360) && s.hides(500), "both are hidden while two faces touch");
	}
	{
		/* We sit still while the tracker's idea of who is who is wrong. */
		Stage s;
		s.run(3, {{left, 0.8f}, {right, 0.1f}});
		s.run(0.3, {{middle, 0.8f}, {{600, 250, 120, 150}, 0.1f}});
		s.run(4, {{left, 0.1f}, {right, 0.8f}});
		check(s.hides(860) && !s.hides(360), "after swapping seats I am hidden and the guest is clear");
	}
	{
		Stage s;
		s.run(3, {{left, 0.8f}, {right, 0.1f}});
		for (float x = 300; x > -90; x -= 25)
			s.run(0.03, {{{x, 250, 120, 150}, 0.8f}, {right, 0.1f}});
		s.run(3, {{right, 0.1f}});
		check(!s.a.whole_frame && !s.hides(860), "when I walk out, the guest stays clear");
		s.run(3, {{left, 0.2f}, {right, 0.1f}});
		check(s.hides(360), "a doubtful new face stays hidden while I am away");
		s.run(3, {{left, 0.05f}, {right, 0.1f}});
		check(!s.hides(360), "an obviously different one becomes clear");
	}
	{
		Stage s;
		s.run(3, {{left, 0.8f}, {right, 0.1f}});
		s.now += 0.5;
		s.run(0.05, {{left, 0.1f}, {right, 0.8f}});
		check(s.hides(360) && s.hides(860), "after a gap in detection everyone is hidden again");
	}
	{
		/* The picture cuts, and we are suddenly in each other's places. */
		Stage s;
		Detection a{left, 0.9f, {}}, b{right, 0.9f, {}};
		a.look[0] = b.look[1] = 1;
		a.has_look = b.has_look = true;
		auto go = [&](double seconds, float l, float r) {
			for (double end = s.now + seconds; s.now < end;) {
				s.a = s.t.update(s.id++, s.now += 1.0 / 30, 1280, 720, {a, b});
				Tracker::Check asked;
				if (s.t.next_check(asked))
					s.t.report(asked, asked.face.box.x == left.x ? l : r, true);
			}
		};
		go(3, 0.8f, 0.1f);
		check(s.hides(360) && !s.hides(860), "before a cut the guest is clear");
		std::swap(a.look, b.look);
		s.a = s.t.update(s.id++, s.now += 1.0 / 30, 1280, 720, {a, b});
		check(s.hides(360) && s.hides(860), "a sudden change of face hides them at once");
		go(2, 0.1f, 0.8f);
		check(!s.hides(360) && s.hides(860), "and within 2 s the right person is hidden");
	}
	{
		/* An answer about me arrives after a guest and I have touched. */
		Stage s;
		s.run(3, {{left, 0.8f}, {right, 0.1f}});
		Tracker::Check asked;
		s.run(0.6, {{left, 0.8f}, {right, 0.1f}}, false);
		for (int i = 0; i < 60 && asked.face.box.x != right.x; i++) {
			s.a = s.t.update(s.id++, s.now += 1.0 / 30, 1280, 720, {{left, 0.9f, {}}, {right, 0.9f, {}}});
			if (s.t.next_check(asked) && asked.face.box.x == left.x)
				s.t.report(asked, 0.8f, true);
		}
		check(asked.face.box.x == right.x && !s.hides(860), "the guest is being checked while clear");
		s.t.interrupted();
		for (int i = 0; i < 20; i++)
			s.t.report(asked, 0.1f, true);
		s.a = s.t.update(s.id++, s.now += 1.0 / 30, 1280, 720, {{left, 0.9f, {}}, {right, 0.9f, {}}});
		check(s.hides(860), "an answer from before a possible swap is ignored");
	}
	{
		Tracker t;
		t.update(1, 1, 1280, 720, {{left, 0.9f, {}}});
		const int before = t.visible()[0].track;
		t.set_rules({true, false});
		t.update(2, 1.03, 1280, 720, {{right, 0.9f, {}}});
		check(t.visible()[0].track != before, "a face number is never given to someone else");
	}

	auto looking = [](float turn, float nod) {
		return Detection{{100, 100, 100, 130}, 0.9f,
				 {130, 140, 170, 140, 150 + turn * 30, 140 + nod * 50, 135, 190, 165, 190}};
	};
	Signature me{}, someone{};
	me[0] = 1;
	someone[1] = 1;
	Quality fine;
	fine.width = 100;
	fine.sharpness = 100;
	fine.complete = true;
	auto teach = [&](bool obey, const Signature &s) {
		Enrollment e;
		double t = 10;
		e.begin(3, t);
		e.samples = {me};
		e.samples.clear();
		for (int i = 0; i < 1200 && e.active(); i++, t += 1.0 / 30) {
			const float turn = !obey ? 0 : e.step() == Enrollment::kLeft ? -0.5f : e.step() == Enrollment::kRight ? 0.5f : 0;
			const float nod = !obey ? 0.5f : e.step() == Enrollment::kUp ? 0.4f : e.step() == Enrollment::kDown ? 0.62f : 0.5f;
			const Detection d = looking(turn, nod);
			if (e.wants(d, t))
				e.add(e.count() < 2 ? me : s, fine);
			e.tick(true, t);
		}
		return e;
	};
	Enrollment good = teach(true, me);
	check(good.step() == Enrollment::kDone && good.count() == 10, "learning a face takes 10 samples");
	check(teach(false, me).step() == Enrollment::kDone, "it still finishes if I hardly turn my head");
	check(teach(true, someone).step() == Enrollment::kFailed, "it fails if someone else takes my place");
	Enrollment gone;
	gone.begin(1, 0);
	gone.tick(false, 2.5);
	check(gone.step() == Enrollment::kFailed, "it fails if I leave");

	const std::string file = data + "/test-face.lock";
	Lock::instance().use_file(file);
	Lock::instance().lock(good.samples, true);
	{
		std::ifstream in(file, std::ios::binary);
		const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		check(bytes.size() > 100 && bytes.find("BLURRY") == std::string::npos, "the saved face is encrypted");
	}
	Lock second;
	second.use_file(file);
	check(second.set() && second.get()->size() == 10 && best_match(*second.get(), me) > 0.99f, "it is remembered after a restart");
	{
		std::fstream edit(file, std::ios::in | std::ios::out | std::ios::binary);
		edit.seekp(150);
		edit.write("damage", 6);
	}
	Lock third;
	third.use_file(file);
	check(!third.set(), "a damaged file is ignored, so everyone is hidden");
	Lock::instance().lock(good.samples, false);
	check(!std::ifstream(file).good() && Lock::instance().set(), "without Remember me nothing is saved");
	Lock::instance().lock(good.samples, true);
	Lock::instance().forget();
	check(!std::ifstream(file).good() && !Lock::instance().set(), "Forget my face deletes it");
}

int main(int argc, char **argv)
{
	if (argc < 4)
		return 2;
	cv::setNumThreads(1);
	setvbuf(stdout, nullptr, _IONBF, 0);
	const std::string what = argv[3];
	if (what == "rules") {
		test_rules(argv[4]);
		return failures ? 1 : 0;
	}
	FaceDetector detector;
	FaceRecognizer recognizer;
	std::string error;
	if (!detector.load(std::string(argv[1]) + "/models/face_detection_yunet_2023mar.onnx", error) ||
	    !recognizer.load(std::string(argv[1]) + "/models/face_recognition_sface_2021dec.onnx", error)) {
		printf("%s\n", error.c_str());
		return 2;
	}
	if (what == "tiny" && argc > 4)
		return measure_tiny(detector, recognizer, argv[2], (float)atof(argv[4]));
	if (what == "measure") {
		std::vector<float> widths;
		for (int i = 4; i < argc; i++)
			widths.push_back((float)atof(argv[i]));
		return measure(detector, recognizer, argv[2], widths.empty() ? std::vector<float>{110, 70, 50, 40, 30, 22} : widths);
	}
	if (what == "poses" && argc > 4) { /* a sheet of the faces in any pictures, with their measured pose */
		std::vector<cv::String> files;
		cv::glob(std::string(argv[2]) + "/*.jpg", files);
		cv::Mat sheet(6 * 170, 10 * 130, CV_8UC3, cv::Scalar(0, 0, 0));
		int n = 0;
		for (const auto &f : files) {
			cv::Mat m = cv::imread(f);
			if (m.empty())
				continue;
			if (m.cols > 1280)
				cv::resize(m, m, cv::Size(1280, m.rows * 1280 / m.cols), 0, 0, cv::INTER_AREA);
			const SmallImage im = to_small(m, 1);
			for (const Detection &d : detector.detect(im)) {
				if (d.score < 0.7f || d.box.w < 35 || n >= 60)
					continue;
				float turn, nod;
				head_pose(d, turn, nod);
				Quality q;
				recognizer.signature(im, d, q);
				const cv::Rect cut = cv::Rect((int)(d.box.x - d.box.w * 0.3f), (int)(d.box.y - d.box.h * 0.2f), (int)(d.box.w * 1.6f),
							      (int)(d.box.h * 1.4f)) & cv::Rect(0, 0, m.cols, m.rows);
				cv::Mat face;
				cv::resize(m(cut), face, cv::Size(130, 140));
				const cv::Point at(n % 10 * 130, n / 10 * 170);
				face.copyTo(sheet(cv::Rect(at, face.size())));
				char line[60];
				snprintf(line, sizeof(line), "%.2f n%.2f %s", turn, nod, q.good() ? "good" : "-");
				cv::putText(sheet, line, at + cv::Point(3, 158), cv::FONT_HERSHEY_SIMPLEX, 0.42, cv::Scalar(255, 255, 255));
				n++;
			}
		}
		cv::imwrite(argv[4], sheet);
		printf("%d faces\n", n);
		return 0;
	}
	const auto all = scenes();
	if (what == "learn" && argc > 5) { /* saves a lock made from one photo, for trying the plugin in OBS */
		Lock::instance().use_file(argv[5]);
		Lock::instance().lock(learn(detector, recognizer, open_portrait(detector, argv[4])), true);
		return 0;
	}
	if (what == "clip" && argc > 5) { /* a stand-in recording of a scene */
		const Scene &scene = all[atoi(argv[4])];
		const int w = argc > 7 ? atoi(argv[6]) : 1280, h = argc > 7 ? atoi(argv[7]) : 720;
		std::vector<Portrait> cast;
		for (const Actor &a : scene.cast)
			cast.push_back(open_portrait(detector, std::string(argv[2]) + "/" + a.portrait + (std::string(a.portrait) == "collins-a" ? ".png" : ".jpg")));
		cv::VideoWriter video(argv[5], cv::CAP_MSMF, cv::VideoWriter::fourcc('H', '2', '6', '4'), 30, cv::Size(w, h));
		for (int i = 0; i < scene.seconds * 30; i++) {
			cv::Mat room(h, w, CV_8UC3, cv::Scalar(120, 130, 140));
			for (size_t c = cast.size(); c-- > 0;)
				put(room, cast[c], scene.cast[c].path(i / 30.0));
			video.write(room);
		}
		return video.isOpened() ? 0 : 1;
	}
	if (argc < 7 || atoi(argv[4]) >= (int)all.size())
		return 2;
	play(detector, recognizer, argv[2], all[atoi(argv[4])], atoi(argv[5]), atoi(argv[6]), argc > 7 ? (float)atof(argv[7]) : 1);
	return failures ? 1 : 0;
}
