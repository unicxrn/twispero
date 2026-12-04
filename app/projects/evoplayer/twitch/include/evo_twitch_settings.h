#pragma once
// evo_twitch_settings.h - the app's settings, in <data root>/twitch_settings.json.
//
// This is the only settings file: the Twitch choices (default quality, chat,
// its text size, third-party emotes, live notifications) and the app's own
// (keyboard, navigation sounds, controller light, debug overlay, the update
// check). EVO's SettingsService reads and writes it through here.
//
// The data root is /data/ps5twitch once the app has lifted its sandbox
// (evo_jailbreak_is_open()), which can take a few seconds after boot. Until
// then settings() returns the defaults and tries the file again on the next
// call; the first call after the sandbox opens reads it. A missing or broken
// file means defaults. Main thread only. Nothing here throws.

#include "twitch/settings.hpp"

namespace evo_twitch {

const twitch::AppSettings& settings() noexcept;

// True once the file has been read (or found missing or broken): from then
// on settings() holds the user's own choices, not just the defaults. Tries
// the read first when it is due, like settings().
bool settings_read() noexcept;

// Keeps `s` for this run and writes it (a .tmp file flushed to the disk, then
// a rename; evo_twitch_file.h). False when the file could not be written
// (always, before the sandbox opens), with the old file left as it was; the
// change still holds until the app closes, and the next save writes it. A
// failure is logged once until a save works again.
bool save_settings(const twitch::AppSettings& s) noexcept;

// Change one setting for this run without writing the file;
// save_settings(settings()) writes them. For changes that come in bursts (R1
// in the player) and for Settings, which writes when it is left.
void set_quality(const char* name) noexcept;  // not one of twitch::kQualities: "auto"
void set_chat_mode(twitch::ChatMode mode) noexcept;
void set_chat_hint_seen(bool seen) noexcept;
void set_keyboard(twitch::Keyboard keyboard) noexcept;
void set_navigation_sounds(bool on) noexcept;
void set_lightbar(bool on) noexcept;
void set_debug_overlay(bool on) noexcept;
void set_chat_text_size(twitch::ChatTextSize size) noexcept;
void set_third_party_emotes(bool on) noexcept;
void set_live_notifications(bool on) noexcept;
void set_home_preview(bool on) noexcept;
void set_check_for_updates(bool on) noexcept;
void set_browse_language(const std::string& code) noexcept;  // not a listed code: ""
// The language after `code` in the Browse list ("" is "All languages"), the
// one before it, and the words for the toast and the page ("German").
std::string next_browse_language(const std::string& code) noexcept;
std::string prev_browse_language(const std::string& code) noexcept;
std::string browse_language_label(const std::string& code) noexcept;

}  // namespace evo_twitch
