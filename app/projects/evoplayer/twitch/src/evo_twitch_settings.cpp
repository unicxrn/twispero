// evo_twitch_settings.cpp - see evo_twitch_settings.h.
//
// State lives in file-scope static storage, placement-new'd on first use and
// never destroyed (same pattern as the State slot in evo_twitch_data.cpp:
// alignas storage + a pointer, no function-local statics). g_loaded is a
// plain bool: the file read is tried at most once, on the first settings()
// or set_*() call after the sandbox opens. The file is read and written
// through evo_twitch_file.h; g_save_failing keeps a failure that comes back
// on every save to one warning.

#include "evo_twitch_settings.h"

#include <stdio.h>

#include <new>
#include <string>

#include "evo_boot_log.h"
#include "evo_twitch_file.h"
#include "twitch/browse.hpp"
#include "evo_data_path.h"
#include "evo_jailbreak.h"

namespace evo_twitch {

namespace {

constexpr const char* kSettingsFile = "twitch_settings.json";
constexpr const char* kSettingsTmpFile = "twitch_settings.json.tmp";
constexpr const char* kSettingsOldFile = "twitch_settings.json.old";
constexpr size_t kMaxSettingsBytes = 64 * 1024;

alignas(twitch::AppSettings) unsigned char g_storage[sizeof(twitch::AppSettings)];
twitch::AppSettings* g_settings = nullptr;
bool g_loaded = false;        // the file has been read (or tried) once
bool g_save_failing = false;  // the last save failed: the next failure isn't logged again

twitch::AppSettings& stored() noexcept {
  if (!g_settings) g_settings = new (g_storage) twitch::AppSettings();
  return *g_settings;
}

// The settings, read from the file first if that is due, so a change made
// through a setter is never overwritten by the read that follows it. A
// missing or broken file (or no memory to read it) means the defaults.
twitch::AppSettings& loaded() noexcept {
  try {
    if (!g_loaded && evo_jailbreak_is_open()) {
      // evo_data_path() reuses one buffer: each path is copied out in turn.
      char oldPath[256];
      snprintf(oldPath, sizeof oldPath, "%s", evo_data_path(kSettingsOldFile));
      std::string json;
      datafile::read(evo_data_path(kSettingsFile), oldPath, json, kMaxSettingsBytes);
      stored() = twitch::parseSettings(json);
      g_loaded = true;
    }
  } catch (...) {
    g_loaded = true;
  }
  return stored();
}

}  // namespace

const twitch::AppSettings& settings() noexcept { return loaded(); }

bool settings_read() noexcept {
  loaded();
  return g_loaded;
}

void set_quality(const char* name) noexcept {
  try {
    const std::string q = name ? name : "";
    loaded().quality = twitch::isQuality(q) ? q : "auto";
  } catch (...) {
    // Out of memory: the setting stays as it was.
  }
}

void set_chat_mode(twitch::ChatMode mode) noexcept { loaded().chatMode = mode; }
void set_chat_hint_seen(bool seen) noexcept { loaded().chatHintSeen = seen; }
void set_keyboard(twitch::Keyboard keyboard) noexcept { loaded().keyboard = keyboard; }
void set_navigation_sounds(bool on) noexcept { loaded().navigationSounds = on; }
void set_lightbar(bool on) noexcept { loaded().lightbar = on; }
void set_debug_overlay(bool on) noexcept { loaded().debugOverlay = on; }
void set_chat_text_size(twitch::ChatTextSize size) noexcept { loaded().chatTextSize = size; }
void set_third_party_emotes(bool on) noexcept { loaded().thirdPartyEmotes = on; }
void set_live_notifications(bool on) noexcept { loaded().liveNotifications = on; }
void set_home_preview(bool on) noexcept { loaded().homePreview = on; }
void set_check_for_updates(bool on) noexcept { loaded().checkForUpdates = on; }

void set_browse_language(const std::string& code) noexcept {
  try {
    loaded().browseLanguage = twitch::isBrowseLanguage(code) ? code : std::string();
  } catch (...) {
  }
}

std::string next_browse_language(const std::string& code) noexcept {
  try {
    return twitch::nextBrowseLanguage(code);
  } catch (...) {
    return code;
  }
}

std::string prev_browse_language(const std::string& code) noexcept {
  try {
    return twitch::prevBrowseLanguage(code);
  } catch (...) {
    return code;
  }
}

std::string browse_language_label(const std::string& code) noexcept {
  try {
    return twitch::browseLanguageLabel(code);
  } catch (...) {
    return std::string("All languages");
  }
}

bool save_settings(const twitch::AppSettings& s) noexcept {
  try {
    stored() = s;
    if (!evo_jailbreak_is_open()) return false;

    // evo_data_path() reuses one buffer: each path is copied out in turn.
    char tmpPath[256], path[256], oldPath[256];
    snprintf(tmpPath, sizeof tmpPath, "%s", evo_data_path(kSettingsTmpFile));
    snprintf(path, sizeof path, "%s", evo_data_path(kSettingsFile));
    snprintf(oldPath, sizeof oldPath, "%s", evo_data_path(kSettingsOldFile));

    const std::string json = twitch::serializeSettings(s);
    if (!datafile::save(tmpPath, path, oldPath, json, "the settings", g_save_failing)) {
      if (!g_save_failing) evo_log_warn("twitch: the settings aren't saved, the next save tries again");
      g_save_failing = true;
      return false;
    }
    if (g_save_failing) evo_log("twitch: saved the settings after all");
    g_save_failing = false;
    return true;
  } catch (...) {
    if (!g_save_failing) evo_log_warn("twitch: save_settings failed with an exception");
    g_save_failing = true;
    return false;
  }
}

}  // namespace evo_twitch
