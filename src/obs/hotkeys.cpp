/*
Blurry - face pixelation filter for OBS Studio
Copyright (C) 2026 Blurry contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "hotkeys.h"

#include <atomic>

#include <obs-module.h>
#include <plugin-support.h>
#include <util/platform.h>

namespace {

struct Switch {
	const char *name;    /* hotkey and text name */
	const char *setting; /* name in our file */
	std::atomic<bool> on{false};
	obs_hotkey_id id = OBS_INVALID_HOTKEY_ID;
	Switch(const char *n, const char *s) : name(n), setting(s) {}
};

Switch switches[] = {{"Blurry.Panic", "panic"}, {"Blurry.Everyone", "everyone"}};
bool loading = false;

void toggle(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	auto *s = static_cast<Switch *>(data);
	if (!pressed)
		return;
	const bool on = !s->on;
	s->on = on;
	obs_log(LOG_INFO, "%s %s", s->setting, on ? "on" : "off");
}

/* OBS does not store plugin hotkeys that belong to no source, so keep our own copy. */
void save_bindings(void *, calldata_t *cd)
{
	auto *changed = static_cast<obs_hotkey_t *>(calldata_ptr(cd, "key"));
	bool ours = false;
	for (const Switch &s : switches)
		ours = ours || (changed && obs_hotkey_get_id(changed) == s.id);
	if (loading || !ours)
		return;
	char *dir = obs_module_config_path("");
	char *path = obs_module_config_path("hotkeys.json");
	if (dir && path) {
		os_mkdirs(dir);
		obs_data_t *data = obs_data_create();
		for (const Switch &s : switches) {
			obs_data_array_t *keys = obs_hotkey_save(s.id);
			obs_data_set_array(data, s.setting, keys);
			obs_data_array_release(keys);
		}
		if (!obs_data_save_json_safe(data, path, "tmp", "bak"))
			obs_log(LOG_WARNING, "could not save the hotkeys");
		obs_data_release(data);
	}
	bfree(path);
	bfree(dir);
}

} // namespace

bool panic_active()
{
	return switches[0].on;
}

bool everyone_active()
{
	return switches[1].on;
}

void hotkeys_load()
{
	char *path = obs_module_config_path("hotkeys.json");
	obs_data_t *data = path ? obs_data_create_from_json_file_safe(path, "bak") : nullptr;
	loading = true;
	for (Switch &s : switches) {
		s.id = obs_hotkey_register_frontend(s.name, obs_module_text(s.name), toggle, &s);
		if (data) {
			obs_data_array_t *keys = obs_data_get_array(data, s.setting);
			obs_hotkey_load(s.id, keys);
			obs_data_array_release(keys);
		}
	}
	loading = false;
	obs_data_release(data);
	bfree(path);
	signal_handler_connect(obs_get_signal_handler(), "hotkey_bindings_changed", save_bindings, nullptr);
}

void hotkeys_unload()
{
	signal_handler_disconnect(obs_get_signal_handler(), "hotkey_bindings_changed", save_bindings, nullptr);
	for (Switch &s : switches)
		obs_hotkey_unregister(s.id);
}
