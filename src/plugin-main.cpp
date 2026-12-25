/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <obs-module.h>
#include <plugin-support.h>
#include <util/platform.h>

#include "core/lock.h"
#include "obs/blurry-filter.h"
#include "obs/hotkeys.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("blurry", "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
	return obs_module_text("Blurry");
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("Blurry.Description");
}

bool obs_module_load(void)
{
	obs_register_source(&blurry_filter_info);
	hotkeys_load();
	char *dir = obs_module_config_path("");
	char *file = obs_module_config_path("face.lock");
	if (dir && file) {
		os_mkdirs(dir);
		blurry::Lock::instance().use_file(file);
	}
	bfree(dir);
	bfree(file);
	obs_log(LOG_INFO, "loaded (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	hotkeys_unload();
	obs_log(LOG_INFO, "unloaded");
}
