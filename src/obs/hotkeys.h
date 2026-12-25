/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

/* Switches that act on every Blurry filter at once.
 *
 * They are global hotkeys because OBS never offers hotkeys on filters: it treats all
 * filters as private, and obs_hotkey_register_source() refuses private sources. */
void hotkeys_load();
void hotkeys_unload();

bool panic_active();         /* pixelate the whole camera */
bool everyone_active();      /* pixelate every face, whoever is locked */
