/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <string>
#include <vector>

namespace blurry {

/* Reads a model file and checks its SHA-256. Returns nothing if either fails. */
std::vector<unsigned char> read_model(const std::string &path, const char *sha256, std::string &error);

} // namespace blurry
