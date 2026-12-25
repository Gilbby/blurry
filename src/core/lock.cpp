/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "lock.h"

#include <windows.h>
#include <dpapi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>

namespace blurry {

static const char kMagic[8] = {'B', 'L', 'U', 'R', 'R', 'Y', '0', '1'};

static std::wstring widen(const std::string &s)
{
	std::vector<wchar_t> out(s.size() + 1);
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), (int)out.size());
	return out.data();
}

Lock &Lock::instance()
{
	static Lock lock;
	return lock;
}

Lock::Signatures Lock::get() const
{
	std::lock_guard<std::mutex> hold(mutex);
	return current;
}

static std::vector<Signature> read_lock(const std::string &path)
{
	std::ifstream in(widen(path), std::ios::binary);
	std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	std::vector<Signature> out;
	if (bytes.empty())
		return out;
	DATA_BLOB sealed{(DWORD)bytes.size(), (BYTE *)bytes.data()}, open{};
	if (!CryptUnprotectData(&sealed, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &open))
		return out;
	const size_t body = open.cbData > sizeof(kMagic) ? open.cbData - sizeof(kMagic) : 0;
	if (body && body % sizeof(Signature) == 0 && memcmp(open.pbData, kMagic, sizeof(kMagic)) == 0) {
		out.resize(body / sizeof(Signature));
		memcpy(out.data(), open.pbData + sizeof(kMagic), body);
		for (const Signature &s : out)
			if (!std::all_of(s.begin(), s.end(), [](float v) { return std::isfinite(v); })) {
				out.clear();
				break;
			}
	}
	SecureZeroMemory(open.pbData, open.cbData);
	LocalFree(open.pbData);
	return out;
}

static void write_lock(const std::string &path, const std::vector<Signature> &signatures)
{
	std::vector<char> plain(sizeof(kMagic) + signatures.size() * sizeof(Signature));
	memcpy(plain.data(), kMagic, sizeof(kMagic));
	memcpy(plain.data() + sizeof(kMagic), signatures.data(), signatures.size() * sizeof(Signature));
	DATA_BLOB open{(DWORD)plain.size(), (BYTE *)plain.data()}, sealed{};
	if (CryptProtectData(&open, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &sealed)) {
		std::ofstream(widen(path), std::ios::binary | std::ios::trunc).write((const char *)sealed.pbData, sealed.cbData);
		LocalFree(sealed.pbData);
	}
	SecureZeroMemory(plain.data(), plain.size());
}

void Lock::use_file(const std::string &path)
{
	std::vector<Signature> saved = path.empty() ? std::vector<Signature>() : read_lock(path);
	std::lock_guard<std::mutex> hold(mutex);
	file = path;
	if (!saved.empty()) {
		current = std::make_shared<const std::vector<Signature>>(std::move(saved));
		locked = true;
	}
}

void Lock::lock(std::vector<Signature> signatures, bool remember)
{
	std::lock_guard<std::mutex> hold(mutex);
	if (!file.empty()) {
		DeleteFileW(widen(file).c_str());
		if (remember)
			write_lock(file, signatures);
	}
	current = std::make_shared<const std::vector<Signature>>(std::move(signatures));
	locked = true;
}

void Lock::forget()
{
	std::lock_guard<std::mutex> hold(mutex);
	if (!file.empty())
		DeleteFileW(widen(file).c_str());
	current.reset();
	locked = false;
}

float best_match(const std::vector<Signature> &known, const Signature &s)
{
	float best = -1;
	for (const Signature &k : known)
		best = std::max(best, similarity(k, s));
	return best;
}

} // namespace blurry
