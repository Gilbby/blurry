/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <functional>
#include <memory>

#include <QDialog>

#include "core/face-worker.h"

class QCheckBox;
class QHBoxLayout;
class QLabel;
class QProgressBar;
class QTimer;

/* Lets the streamer pick their own face, then learns it. The window is left out of
 * screen capture, because it shows real faces. */
class LockDialog : public QDialog {
public:
	using Text = std::function<QString(const char *)>;
	LockDialog(std::shared_ptr<blurry::FaceWorker> worker, Text text, std::function<void()> locked, QWidget *parent);
	~LockDialog() override;

protected:
	void showEvent(QShowEvent *event) override;

private:
	void refresh();
	void choose(int track);

	std::shared_ptr<blurry::FaceWorker> worker;
	Text text;
	std::function<void()> on_locked;
	QLabel *message;
	QWidget *row;
	QHBoxLayout *faces;
	QProgressBar *bar;
	QCheckBox *remember;
	QTimer *timer;
	std::vector<int> shown;
	bool learning = false;
};
