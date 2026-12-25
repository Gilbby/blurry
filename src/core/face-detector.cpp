/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "face-detector.h"

#include <algorithm>
#include <cmath>

#pragma warning(push, 0)
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect/face.hpp>
#pragma warning(pop)

#include "model-file.h"

namespace blurry {

static const char *kModelHash = "8f2383e4dd3cfbb4553ea8718107fc0423210dc964f9f4280604804ed2552fa4";

/* Low on purpose: blurring something that is not a face is harmless. */
static constexpr float kMinScore = 0.45f;

struct FaceDetector::Impl {
	cv::Ptr<cv::FaceDetectorYN> net;
};

FaceDetector::FaceDetector() : impl(new Impl) {}
FaceDetector::~FaceDetector() = default;

bool FaceDetector::load(const std::string &path, std::string &error)
{
	const std::vector<unsigned char> bytes = read_model(path, kModelHash, error);
	if (bytes.empty())
		return false;
	try {
		impl->net = cv::FaceDetectorYN::create("onnx", bytes, {}, cv::Size(320, 320), kMinScore, 0.3f, 200);
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
	return !impl->net.empty();
}

static float overlap(const Rect &a, const Rect &b)
{
	const float w = std::min(a.x + a.w, b.x + b.w) - std::max(a.x, b.x);
	const float h = std::min(a.y + a.h, b.y + b.h) - std::max(a.y, b.y);
	if (w <= 0 || h <= 0)
		return 0;
	return w * h / std::min(a.w * a.h, b.w * b.h);
}

std::vector<Detection> FaceDetector::detect(const SmallImage &image)
{
	std::vector<Detection> found;
	const cv::Mat bgra(image.height, image.width, CV_8UC4, const_cast<unsigned char *>(image.bgra.data()));
	cv::Mat bgr;
	cv::cvtColor(bgra, bgr, cv::COLOR_BGRA2BGR);

	/* YuNet is weak on faces above about 300 px, so look again at a smaller size for
	 * people close to the camera. */
	for (const float shrink : {1.0f, 0.4f}) {
		cv::Mat view = bgr;
		if (shrink < 1.0f) {
			if (image.width < 200)
				break;
			cv::resize(bgr, view, cv::Size(), shrink, shrink, cv::INTER_AREA);
		}
		cv::Mat faces;
		impl->net->setInputSize(view.size());
		impl->net->detect(view, faces);
		const float k = image.scale * image.width / view.cols;
		for (int i = 0; i < faces.rows; i++) {
			const float *f = faces.ptr<float>(i);
			Detection d;
			d.box = {f[0] * k, f[1] * k, f[2] * k, f[3] * k};
			for (int n = 0; n < 10; n++)
				d.landmarks[n] = f[4 + n] * k;
			d.score = f[14];
			if (!(d.box.w > 0 && d.box.h > 0))
				continue;
			auto same = std::find_if(found.begin(), found.end(),
						 [&](const Detection &o) { return overlap(o.box, d.box) > 0.5f; });
			if (same == found.end())
				found.push_back(d);
			else if (d.score > same->score)
				*same = d;
		}
	}
	return found;
}

SmallImage enlarge(SmallImage image, int times)
{
	if (image.width >= kTinyWidth || times < 2 || image.bgra.empty())
		return image;
	SmallImage out;
	out.width = image.width * times;
	out.height = image.height * times;
	out.scale = image.scale / times;
	out.bgra.resize((size_t)out.width * out.height * 4);
	cv::Mat to(out.height, out.width, CV_8UC4, out.bgra.data());
	cv::resize(cv::Mat(image.height, image.width, CV_8UC4, image.bgra.data()), to, to.size(), 0, 0, cv::INTER_CUBIC);
	return out;
}

void add_looks(const SmallImage &image, std::vector<Detection> &faces)
{
	const cv::Mat all(image.height, image.width, CV_8UC4, const_cast<unsigned char *>(image.bgra.data()));
	for (Detection &d : faces) {
		const float k = 1.0f / image.scale;
		const cv::Rect box = cv::Rect((int)(d.box.x * k), (int)(d.box.y * k), (int)(d.box.w * k), (int)(d.box.h * k)) &
				     cv::Rect(0, 0, all.cols, all.rows);
		if (box.width < 8 || box.height < 8)
			continue;
		cv::Mat tiny;
		cv::resize(all(box), tiny, cv::Size(8, 8), 0, 0, cv::INTER_AREA);
		/* Remove brightness and contrast, which change with the light. */
		float mean = 0, spread = 0;
		for (int i = 0; i < 64; i++)
			for (int c = 0; c < 3; c++)
				mean += d.look[i * 3 + c] = tiny.data[i * 4 + c];
		mean /= d.look.size();
		for (float &v : d.look) {
			v -= mean;
			spread += v * v;
		}
		spread = std::sqrt(std::max(1.0f, spread));
		for (float &v : d.look)
			v /= spread;
		d.has_look = true;
	}
}

float same_look(const Detection &a, const Detection &b)
{
	if (!a.has_look || !b.has_look)
		return 1;
	float dot = 0;
	for (size_t i = 0; i < a.look.size(); i++)
		dot += a.look[i] * b.look[i];
	return dot;
}

} // namespace blurry
