/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "face-recognizer.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#pragma warning(push, 0)
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect/face.hpp>
#pragma warning(pop)

#include "model-file.h"

namespace blurry {

static const char *kModelHash = "0ba9fbfa01b5270c96627c4ef784da859931e02f04419c829e83484087c34e79";

struct FaceRecognizer::Impl {
	cv::Ptr<cv::FaceRecognizerSF> net;
};

FaceRecognizer::FaceRecognizer() : impl(new Impl) {}
FaceRecognizer::~FaceRecognizer() = default;

bool FaceRecognizer::load(const std::string &path, std::string &error)
{
	const std::vector<unsigned char> bytes = read_model(path, kModelHash, error);
	if (bytes.empty())
		return false;
	try {
		impl->net = cv::FaceRecognizerSF::create("onnx", bytes, {});
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
	return !impl->net.empty();
}

void head_pose(const Detection &face, float &turn, float &nod)
{
	const float *p = face.landmarks; /* two eyes, nose, two mouth corners */
	const float eye_x = (p[0] + p[2]) / 2, eye_y = (p[1] + p[3]) / 2;
	const float mouth_x = (p[6] + p[8]) / 2, mouth_y = (p[7] + p[9]) / 2;
	/* Work along the face's own axes so a tilted head does not look turned. */
	const float down_x = mouth_x - eye_x, down_y = mouth_y - eye_y;
	const float tall = std::max(1.0f, std::hypot(down_x, down_y));
	const float nx = p[4] - eye_x, ny = p[5] - eye_y;
	const float across = (nx * down_y - ny * down_x) / tall;
	nod = std::clamp((nx * down_x + ny * down_y) / (tall * tall), 0.0f, 1.0f);
	turn = std::clamp(across / (tall * 0.6f), -1.0f, 1.0f);
}

Signature FaceRecognizer::signature(const SmallImage &image, const Detection &face, Quality &quality)
{
	const cv::Mat bgra(image.height, image.width, CV_8UC4, const_cast<unsigned char *>(image.bgra.data()));
	const float k = 1.0f / image.scale;
	/* Only the area around the face is needed. */
	const cv::Rect area = cv::Rect((int)((face.box.x - face.box.w) * k), (int)((face.box.y - face.box.h * 0.6f) * k),
				       (int)(face.box.w * 3 * k), (int)(face.box.h * 2.2f * k)) &
			      cv::Rect(0, 0, bgra.cols, bgra.rows);
	if (area.width < 8 || area.height < 8)
		throw std::runtime_error("face is outside the picture");
	cv::Mat bgr, row(1, 15, CV_32F), aligned, grey, edges, feature;
	cv::cvtColor(bgra(area), bgr, cv::COLOR_BGRA2BGR);
	float *r = row.ptr<float>();
	r[0] = face.box.x * k - area.x;
	r[1] = face.box.y * k - area.y;
	r[2] = face.box.w * k;
	r[3] = face.box.h * k;
	for (int i = 0; i < 10; i++)
		r[4 + i] = face.landmarks[i] * k - (i % 2 ? area.y : area.x);
	r[14] = face.score;
	impl->net->alignCrop(bgr, row, aligned);
	impl->net->feature(aligned, feature);

	float turn, nod;
	head_pose(face, turn, nod);
	cv::cvtColor(aligned, grey, cv::COLOR_BGR2GRAY);
	cv::Laplacian(grey, edges, CV_32F);
	cv::Scalar mean, deviation;
	cv::meanStdDev(edges, mean, deviation);
	quality.score = face.score;
	quality.complete = face.box.x * k > 2 && face.box.y * k > 2 && (face.box.x + face.box.w) * k < bgra.cols - 2 &&
			   (face.box.y + face.box.h) * k < bgra.rows - 2;
	quality.width = face.box.w * std::min(k, 1.0f); /* enlarging adds no detail */
	if (k > 1.0f)
		quality.least_width = kTinyFace;
	quality.turn = std::fabs(turn);
	quality.sharpness = (float)(deviation[0] * deviation[0]);
	quality.brightness = (float)cv::mean(grey)[0];

	Signature s;
	float length = 0;
	for (int i = 0; i < 128; i++) {
		s[i] = feature.ptr<float>()[i];
		length += s[i] * s[i];
	}
	length = std::max(1e-6f, std::sqrt(length));
	for (float &v : s)
		v /= length;
	return s;
}

float similarity(const Signature &a, const Signature &b)
{
	float dot = 0;
	for (int i = 0; i < 128; i++)
		dot += a[i] * b[i];
	return dot;
}

} // namespace blurry
