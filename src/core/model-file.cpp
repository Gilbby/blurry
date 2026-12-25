/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "model-file.h"

#include <windows.h>
#include <bcrypt.h>

#include <fstream>
#include <iterator>

namespace blurry {

static std::string hash_of(const std::vector<unsigned char> &data)
{
	unsigned char hash[32];
	if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(data.data()), (ULONG)data.size(), hash,
		       sizeof(hash)) != 0)
		return "";
	std::string out;
	for (unsigned char b : hash) {
		out += "0123456789abcdef"[b >> 4];
		out += "0123456789abcdef"[b & 15];
	}
	return out;
}

std::vector<unsigned char> read_model(const std::string &path, const char *sha256, std::string &error)
{
	std::vector<wchar_t> wide(path.size() + 1);
	MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wide.data(), (int)wide.size());
	std::ifstream file(wide.data(), std::ios::binary);
	std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	const std::string name = path.substr(path.find_last_of("/\\") + 1);
	if (bytes.empty())
		error = "face model is missing: " + name;
	else if (hash_of(bytes) != sha256)
		error = "face model is damaged: " + name;
	else
		return bytes;
	return {};
}

} // namespace blurry
