#pragma once
// evo_twitch_update.h - the update check: once a run, about 20 s after the
// app starts, the homebrew store is asked whether a newer release of this app
// is out (twitch/update.hpp: its content version above this build's, status
// "available", not a prerelease).
//
// It waits for the settings file to be read (the sandbox open), so that
// Settings > Twitch > Check for updates is the user's own choice; while that
// is off nothing is asked at all, and turning it on later in the run asks
// then. The request carries a User-Agent of the app's name and version
// ("Twispero/1.2.0") and nothing else, over verified TLS. It runs on a
// thread of its own that ends with it, so a store that is slow or down
// holds up nothing else (the data service's workers would make Home wait
// behind it).
//
// One line goes to the log with the outcome. Only a newer release shows: one
// notice for a toast (update_take_notice) and a line on the About page
// (update_available). Anything else stays quiet: a title the store doesn't
// list (the dev build's slot answers 404), no connection, an answer that
// can't be read.
//
// Main thread only. Nothing here throws. No core headers here.

#include <string>

namespace evo_twitch {

// Once, before update_frame() does anything: which build this is. name and
// version make the User-Agent and the notice ("Twispero", "1.2.0"); titleId
// is the store's key and contentVersion what the store's entry is compared
// with (param.json's titleId and contentVersion). Copied. The 20 s count
// starts here. Later calls do nothing.
void update_start(const char* name, const char* version, const char* titleId, const char* contentVersion) noexcept;

// Once per frame: asks once it's due, and takes the answer in when it's back.
void update_frame() noexcept;

// The newer release's version ("1.3.0"), or "" when there is none (or no
// answer yet). The same buffer for the life of the app.
const char* update_available() noexcept;

// The notice for a newer release, handed out once: *headline gets
// "Twispero 1.3.0 is out", *detail "Get it from the homebrew store". False
// when there is none to take.
bool update_take_notice(std::string* headline, std::string* detail) noexcept;

}  // namespace evo_twitch
