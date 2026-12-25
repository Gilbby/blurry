/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

/* Uses the real lock window with a made-up camera: two portraits. ui-test <data folder> <people folder> <output folder> */
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QTimer>

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include "core/lock.h"
#include "ui/lock-dialog.h"

using namespace blurry;

static int failures = 0;

static void check(bool ok, const std::string &what)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
	if (!ok)
		failures++;
}

struct Portrait {
	cv::Mat image;
	Detection face;
};

static SmallImage to_small(const cv::Mat &bgr)
{
	SmallImage s;
	s.width = bgr.cols;
	s.height = bgr.rows;
	cv::Mat bgra;
	cv::cvtColor(bgr, bgra, cv::COLOR_BGR2BGRA);
	s.bgra.assign(bgra.data, bgra.data + bgra.total() * 4);
	return s;
}

static Portrait open_portrait(FaceDetector &detector, const std::string &path)
{
	Portrait p;
	cv::Mat m = cv::imread(path);
	if (m.cols > 640)
		cv::resize(m, m, cv::Size(640, m.rows * 640 / m.cols), 0, 0, cv::INTER_AREA);
	for (const Detection &d : detector.detect(to_small(m)))
		if (d.box.w * d.score > p.face.box.w * p.face.score)
			p.face = d;
	const Rect &f = p.face.box;
	const cv::Rect cut = cv::Rect((int)(f.x - f.w * 0.6f), (int)(f.y - f.h * 0.5f), (int)(f.w * 2.2f), (int)(f.h * 2)) &
			     cv::Rect(0, 0, m.cols, m.rows);
	const float k = 190 / f.h;
	cv::resize(m(cut), p.image, cv::Size(), k, k, cv::INTER_LINEAR);
	for (int i = 0; i < 10; i++)
		p.face.landmarks[i] = (p.face.landmarks[i] - (i % 2 ? cut.y : cut.x)) * k;
	return p;
}

int main(int argc, char **argv)
{
	QApplication app(argc, argv);
	if (argc < 4)
		return 2;
	setvbuf(stdout, nullptr, _IONBF, 0);
	const std::string data = argv[1], people = argv[2];
	const QString out = QString::fromLocal8Bit(argv[3]);
	const std::string detector_file = data + "/models/face_detection_yunet_2023mar.onnx";
	const std::string recognizer_file = data + "/models/face_recognition_sface_2021dec.onnx";
	FaceDetector detector;
	std::string error;
	check(detector.load(detector_file, error), "model loads");
	const Portrait me = open_portrait(detector, people + "/collins-a.png"), guest = open_portrait(detector, people + "/ochoa-a.jpg");

	QFile ini(QString::fromStdString(data) + "/locale/en-US.ini");
	ini.open(QIODevice::ReadOnly);
	const QString words = QString::fromUtf8(ini.readAll());
	QStringList missing;
	auto text = [&](const char *key) {
		const auto m = QRegularExpression("^" + QRegularExpression::escape(key) + "=\"(.*)\"\\r?$",
						  QRegularExpression::MultilineOption).match(words);
		if (!m.hasMatch())
			missing << key;
		return m.captured(1);
	};

	auto worker = std::make_shared<FaceWorker>();
	worker->start(detector_file, recognizer_file);
	const std::string file = (out + "/face.lock").toStdString();
	Lock::instance().use_file(file);
	Lock::instance().forget();
	bool locked = false, here = true;
	auto *dialog = new LockDialog(worker, text, [&] { locked = true; }, nullptr);
	QPointer<LockDialog> alive = dialog;
	dialog->show();
	DWORD affinity = 0;
	GetWindowDisplayAffinity((HWND)dialog->winId(), &affinity);
	check(affinity == 0x11, "the window is left out of screen capture");

	uint64_t id = 1;
	const auto start = std::chrono::steady_clock::now();
	auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
	QTimer camera;
	QObject::connect(&camera, &QTimer::timeout, [&] {
		cv::Mat room(720, 1280, CV_8UC3, cv::Scalar(120, 130, 140));
		if (here)
			me.image.copyTo(room(cv::Rect(80, 150, me.image.cols, me.image.rows)));
		if (seconds() > 1.5)
			guest.image.copyTo(room(cv::Rect(720, 150, guest.image.cols, guest.image.rows)));
		room.at<cv::Vec3b>(5, (int)(id % 1000)) = cv::Vec3b(); /* a picture that never changes counts as frozen */
		SmallImage s = to_small(room);
		worker->submit(id, seconds() + 1, 1280, 720, std::move(s));
		id++;
	});
	camera.start(50);

	auto wait = [&](double most, const std::function<bool()> &done) {
		const double from = seconds();
		while (seconds() - from < most && !done())
			QApplication::processEvents(QEventLoop::WaitForMoreEvents, 20);
		return done();
	};
	auto buttons = [&] {
		QList<QPushButton *> list;
		for (QPushButton *b : dialog->findChildren<QPushButton *>())
			if (!b->icon().isNull() && b->isVisible())
				list << b;
		return list;
	};
	auto shows = [&](const char *key) {
		const QString want = text(key);
		for (QLabel *l : dialog->findChildren<QLabel *>())
			if (l->text() == want)
				return true;
		return false;
	};
	auto save = [&](const char *name) {
		wait(0.3, [] { return false; });
		dialog->grab().save(out + "/" + name + ".png");
	};

	check(shows("Blurry.Lock.NoFaces"), "it says so when nobody is visible");
	check(wait(10, [&] { return buttons().size() == 2; }), "both people are offered");
	save("choose");
	if (buttons().isEmpty())
		return 1;

	buttons()[0]->click();
	wait(0.5, [] { return false; });
	here = false;
	check(wait(8, [&] { return shows("Blurry.Lock.Failed"); }) && !Lock::instance().set(), "it fails if I leave");
	save("failed");
	here = true;
	check(wait(8, [&] { return buttons().size() == 2; }), "then the faces are offered again");
	/* I came back as a new face, so I may now be on either side. */
	int mine = 0;
	const auto offered = worker->progress().people;
	for (int i = 0; i < (int)offered.size(); i++)
		if (offered[i].track > offered[mine].track)
			mine = i;
	buttons()[mine]->click();
	check(wait(5, [&] { return shows("Blurry.Lock.Left"); }), "it asks me to turn my head");
	save("learning");
	check(wait(30, [&] { return locked; }), "it finishes even if I hardly turn my head");
	save("done");
	printf("      %d samples, %.1f s in total\n", worker->progress().samples, seconds());

	FaceRecognizer recognizer;
	recognizer.load(recognizer_file, error);
	auto match = [&](const std::string &name) {
		const Portrait p = open_portrait(detector, people + "/" + name);
		const SmallImage s = to_small(p.image);
		Quality q;
		for (const Detection &d : detector.detect(s))
			if (d.score > 0.7f)
				return best_match(*Lock::instance().get(), recognizer.signature(s, d, q));
		return -1.0f;
	};
	if (locked) {
		const float me_now = match("collins-b.jpg"), theirs = match("ochoa-a.jpg");
		printf("      another photo of me %.2f, the guest %.2f\n", me_now, theirs);
		check(me_now > 0.5f && theirs < 0.33f, "it learned the person who was clicked");
		check(QFile::exists(QString::fromStdString(file)), "and remembered them");
		/* The rules start as only-me here, so the worker must find me again by itself. */
		worker->set_rules({true, false});
		check(wait(5, [&] { return worker->me_found() && !worker->whole_frame(); }), "I am recognised straight away");
	}
	dialog->close();
	wait(1, [&] { return alive.isNull(); });
	check(alive.isNull(), "the window closes");
	check(worker->progress().people.empty(), "its pictures are dropped");
	check(missing.isEmpty(), "every text exists " + missing.join(" ").toStdString());
	Lock::instance().forget();
	return failures ? 1 : 0;
}
