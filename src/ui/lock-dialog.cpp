/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "lock-dialog.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <windows.h>

using blurry::Enrollment;

LockDialog::LockDialog(std::shared_ptr<blurry::FaceWorker> w, Text t, std::function<void()> locked, QWidget *parent)
	: QDialog(parent),
	  worker(std::move(w)),
	  text(std::move(t)),
	  on_locked(std::move(locked))
{
	setAttribute(Qt::WA_DeleteOnClose);
	setWindowTitle(text("Blurry.Lock.Title"));
	setMinimumWidth(460);
	message = new QLabel(text("Blurry.Lock.NoFaces"));
	message->setWordWrap(true);
	row = new QWidget;
	row->setMinimumHeight(170);
	faces = new QHBoxLayout(row);
	bar = new QProgressBar;
	bar->setRange(0, Enrollment::kDone);
	bar->setTextVisible(false);
	bar->hide();
	remember = new QCheckBox(text("Blurry.Lock.Remember"));
	remember->setChecked(true);
	auto *privacy = new QLabel(text("Blurry.Lock.Privacy"));
	privacy->setWordWrap(true);
	privacy->setEnabled(false);
	auto *close_button = new QPushButton(text("Blurry.Lock.Close"));
	QObject::connect(close_button, &QPushButton::clicked, this, [this] { close(); });

	auto *layout = new QVBoxLayout(this);
	layout->addWidget(message);
	layout->addWidget(row);
	layout->addWidget(bar);
	layout->addWidget(remember);
	layout->addWidget(privacy);
	layout->addWidget(close_button, 0, Qt::AlignRight);

	worker->watch(true);
	timer = new QTimer(this);
	QObject::connect(timer, &QTimer::timeout, this, [this] { refresh(); });
	timer->start(150);
}

LockDialog::~LockDialog()
{
	worker->watch(false);
	if (learning)
		worker->cancel_enroll();
}

void LockDialog::showEvent(QShowEvent *event)
{
	/* The faces stay hidden until Windows agrees to keep this window out of capture. */
	if (!SetWindowDisplayAffinity((HWND)winId(), 0x11 /* WDA_EXCLUDEFROMCAPTURE */)) {
		timer->stop();
		message->setText(text("Blurry.Lock.NotPrivate"));
	}
	QDialog::showEvent(event);
}

void LockDialog::choose(int track)
{
	learning = true;
	remember->setEnabled(false);
	bar->show();
	worker->enroll(track, remember->isChecked());
}

void LockDialog::refresh()
{
	const auto p = worker->progress();
	if (learning) {
		row->hide();
		bar->setValue(p.step);
		static const char *const prompts[] = {"Blurry.Lock.Straight", "Blurry.Lock.Left", "Blurry.Lock.Right",
						      "Blurry.Lock.Up",       "Blurry.Lock.Down", "Blurry.Lock.Done",
						      "Blurry.Lock.Failed"};
		message->setText(text(prompts[p.step]));
		if (p.step == Enrollment::kDone) {
			learning = false;
			timer->stop();
			bar->setValue(bar->maximum());
			worker->watch(false);
			on_locked();
		} else if (p.step == Enrollment::kFailed) {
			learning = false;
			timer->stop();
			bar->hide();
			remember->setEnabled(true);
			/* Leave the reason on screen for a moment, then offer the faces again. */
			QTimer::singleShot(4000, this, [this] {
				shown.clear();
				timer->start(150);
			});
		}
		return;
	}

	row->show();
	message->setText(text(p.people.empty() ? "Blurry.Lock.NoFaces" : "Blurry.Lock.Choose"));
	/* Keep the buttons while the same people are visible, so a click is not lost. */
	std::vector<int> now;
	for (const auto &person : p.people)
		now.push_back(person.track);
	const bool same = now == shown;
	if (!same) {
		while (QLayoutItem *item = faces->takeAt(0)) {
			delete item->widget();
			delete item;
		}
		shown = now;
	}
	for (size_t i = 0; i < p.people.size(); i++) {
		const auto &person = p.people[i];
		const QImage image(person.bgra.data(), person.width, person.height, person.width * 4, QImage::Format_RGB32);
		auto *button = same ? static_cast<QPushButton *>(faces->itemAt((int)i)->widget()) : new QPushButton;
		button->setIcon(QPixmap::fromImage(image.copy()));
		button->setIconSize(QSize(person.width, person.height));
		if (!same) {
			button->setAccessibleName(text("Blurry.Lock.Person") + " " + QString::number(i + 1));
			const int track = person.track;
			QObject::connect(button, &QPushButton::clicked, this, [this, track] { choose(track); });
			faces->addWidget(button);
		}
	}
}
