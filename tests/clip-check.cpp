/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

/* Runs a recorded clip through the same code as the filter, then looks for faces in the
 * result. Usage: clip-check <data folder> <clip> <output folder> [camera height] [my photos...]
 * With photos of one person, only they should be hidden. Without, everyone should be.
 *
 * A clean report is not proof: the detector can also miss a face that people would
 * recognise, for example from the side. Watch the output video as well. */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <string>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>

#include "core/face-detector.h"
#include "core/face-recognizer.h"
#include "core/lock.h"
#include "core/tracker.h"

using namespace blurry;

static SmallImage shrink(const cv::Mat &frame, int width = kAnalysisWidth)
{
	SmallImage s;
	s.width = std::min(frame.cols, width);
	s.height = std::max(1, frame.rows * s.width / frame.cols);
	s.scale = (float)frame.cols / s.width;
	cv::Mat small, bgra;
	cv::resize(frame, small, cv::Size(s.width, s.height), 0, 0, cv::INTER_AREA);
	cv::cvtColor(small, bgra, cv::COLOR_BGR2BGRA);
	s.bgra.assign(bgra.data, bgra.data + bgra.total() * 4);
	return enlarge(std::move(s));
}

static cv::Mat pixelate(const cv::Mat &frame, const Plan &plan, int intensity)
{
	std::vector<Region> regions = plan.regions;
	if (plan.whole_frame)
		regions = {whole_frame_region(frame.cols, frame.rows, intensity)};
	cv::Mat out = frame.clone();
	const cv::Rect all(0, 0, frame.cols, frame.rows);
	for (const Region &r : regions) {
		const float bw = r.area.w / r.cols, bh = r.area.h / r.rows;
		for (int y = 0; y < r.rows; y++)
			for (int x = 0; x < r.cols; x++) {
				const cv::Point a((int)std::lround(r.area.x + x * bw), (int)std::lround(r.area.y + y * bh));
				const cv::Point b((int)std::lround(r.area.x + (x + 1) * bw), (int)std::lround(r.area.y + (y + 1) * bh));
				const cv::Rect block = cv::Rect(a, b) & all;
				if (block.area() <= 0)
					continue;
				cv::Mat inside(block.size(), CV_8U);
				for (int v = 0; v < block.height; v++)
					for (int u = 0; u < block.width; u++)
						inside.at<uint8_t>(v, u) = r.covers(block.x + u + 0.5f, block.y + v + 0.5f) ? 255 : 0;
				out(block).setTo(cv::mean(frame(block)), inside);
			}
	}
	return out;
}

int main(int argc, char **argv)
{
	if (argc < 4)
		return 2;
	cv::setNumThreads(1);
	const std::string folder = argv[3];
	const int height = argc > 4 ? atoi(argv[4]) : 0;
	FaceDetector detector, judge;
	std::string error;
	const std::string model = std::string(argv[1]) + "/models/face_detection_yunet_2023mar.onnx";
	cv::VideoCapture clip(argv[2]);
	if (!detector.load(model, error) || !judge.load(model, error) || !clip.isOpened()) {
		printf("cannot open the clip or the model %s\n", error.c_str());
		return 2;
	}
	double fps = clip.get(cv::CAP_PROP_FPS);
	if (!(fps > 1 && fps < 240))
		fps = 30;
	/* The filter's 100 ms delay, with results about 60 ms late. */
	const int delay = std::max(2, (int)std::lround(fps * 0.1)), late = std::max(1, (int)std::lround(fps * 0.06));

	FaceRecognizer recognizer;
	std::vector<Signature> me;
	for (int i = 5; i < argc; i++) {
		cv::Mat photo = cv::imread(argv[i]);
		if (photo.empty() || (!me.size() && !recognizer.load(std::string(argv[1]) + "/models/face_recognition_sface_2021dec.onnx", error)))
			continue;
		if (photo.cols > 1280)
			cv::resize(photo, photo, cv::Size(1280, photo.rows * 1280 / photo.cols), 0, 0, cv::INTER_AREA);
		const auto faces = detector.detect(shrink(photo));
		Quality q;
		Detection main;
		for (const Detection &d : faces)
			if (d.score * d.box.w > main.score * main.box.w && d.score > 0.8f)
				main = d;
		if (main.score > 0)
			me.push_back(recognizer.signature(shrink(photo, 1280), main, q));
		else
			printf("no clear face in %s\n", argv[i]);
	}
	if (argc > 5 && me.empty())
		return 2;

	Tracker tracker;
	tracker.set_rules({!me.empty(), false});
	int guest_frames = 0;
	std::deque<Analysis> pending, known;
	std::deque<cv::Mat> frames;
	cv::VideoWriter video;
	int index = 0, shown = 0, whole = 0, held = 0, flagged = 0;
	cv::Mat last;
	auto show = [&](int id) {
		const cv::Mat frame = frames.front();
		Plan plan;
		cv::Mat out;
		if (plan_frame(known, id, 1.6f, 50, plan)) {
			out = pixelate(frame, plan, 50);
			whole += plan.whole_frame;
		} else {
			held++;
			if (last.empty())
				return;
			out = last;
		}
		last = out;
		shown++;
		if (!video.isOpened())
			video.open(folder + "/output.mp4", cv::CAP_MSMF, cv::VideoWriter::fourcc('H', '2', '6', '4'), fps, out.size());
		video.write(out);
		if (plan.whole_frame)
			return;
		for (const Detection &d : judge.detect(shrink(out))) {
			/* A face that is still pixelated can be detected; look for sharp ones. */
			const cv::Rect box = cv::Rect((int)d.box.x, (int)d.box.y, (int)d.box.w, (int)d.box.h) &
					     cv::Rect(0, 0, out.cols, out.rows);
			if (d.score < 0.6f || box.area() < 100)
				continue;
			cv::Mat difference;
			cv::absdiff(out(box), frame(box), difference);
			const double same = 1.0 - (double)cv::countNonZero(difference.reshape(1) > 2) / difference.reshape(1).total();
			if (same > 0.5) {
				if (!me.empty()) {
					Quality q;
					if (best_match(me, recognizer.signature(shrink(out, 1280), d, q)) < Tracker::kMaybeMe) {
						guest_frames++;
						continue;
					}
				}
				flagged++;
				printf("frame %d at %.2f s: a face is visible\n", id, (id - 1) / fps);
				if (flagged <= 20) {
					cv::Mat marked = out.clone();
					cv::rectangle(marked, box, cv::Scalar(0, 0, 255), 3);
					cv::imwrite(folder + "/visible-" + std::to_string(id) + ".png", marked);
				}
				break;
			}
		}
	};

	for (cv::Mat frame; clip.read(frame);) {
		if (height && height != frame.rows)
			cv::resize(frame, frame, cv::Size(frame.cols * height / frame.rows / 2 * 2, height), 0, 0,
				   height < frame.rows ? cv::INTER_AREA : cv::INTER_CUBIC);
		index++;
		frames.push_back(frame.clone());
		const SmallImage small = shrink(frame);
		std::vector<Detection> faces = detector.detect(small);
		add_looks(small, faces);
		pending.push_back(tracker.update(index, 1 + index / fps, frame.cols, frame.rows, faces));
		Tracker::Check asked;
		if (!me.empty() && tracker.next_check(asked)) {
			Quality q;
			float match = 0;
			bool good = false;
			try {
				match = best_match(me, recognizer.signature(shrink(frame, 1280), asked.face, q));
				good = q.good();
			} catch (...) {
			}
			tracker.report(asked, match, good);
		}
		while (!pending.empty() && (int)pending.front().frame <= index - late) {
			known.push_back(pending.front());
			pending.pop_front();
		}
		while (known.size() > 2 && (int)known[1].frame < index - delay)
			known.pop_front();
		if ((int)frames.size() > delay) {
			show(index - delay);
			frames.pop_front();
		}
	}
	printf("%d frames shown: %d with a visible face, %d fully pixelated, %d repeated\n", shown, flagged, whole, held);
	if (!me.empty())
		printf("%d clear views of guests\n", guest_frames);
	return shown > 0 && flagged == 0 ? 0 : 1;
}
