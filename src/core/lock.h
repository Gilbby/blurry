/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "face-recognizer.h"

namespace blurry {

/* The one person every Blurry filter protects. Shared, so that the copy OBS puts on air
 * in Studio Mode knows them too. Holds signatures only, never pictures. */
class Lock {
public:
	static Lock &instance();

	using Signatures = std::shared_ptr<const std::vector<Signature>>;
	Signatures get() const; /* null when nobody is locked */
	bool set() const { return locked; }

	/* Reads and writes a file only this Windows user can decrypt. */
	void use_file(const std::string &path);
	void lock(std::vector<Signature> signatures, bool remember);
	void forget();

private:
	mutable std::mutex mutex;
	Signatures current;
	std::atomic<bool> locked{false};
	std::string file;
};

/* The best match against any of the locked person's signatures. */
float best_match(const std::vector<Signature> &known, const Signature &s);

} // namespace blurry
