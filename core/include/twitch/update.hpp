#pragma once
#include <string>

#include "twitch/http.hpp"

namespace twitch {

// The update check. The homebrew store (ProsperoStore; homebrew.page's API
// answers 301 to it) keeps one JSON entry per app, by title id
// (checked live 2026-12-03):
//   https://prosperostore.net/api/v1/apps/PPSA99474.json
// Among its fields: "version" ("1.1.0", what people read), "content_version"
// ("01.001.000", param.json's contentVersion, what consoles compare),
// "status" ("available") and "prerelease" (false). A title the store doesn't
// list answers 404 with an HTML page.

// The entry's address for a title id, four capital letters and five digits
// ("PPSA99474"); "" for anything else.
std::string storeEntryUrl(const std::string& titleId);

// Compares two dotted versions part by part, each part as a whole number of
// any length: "01.002.000" > "01.001.000", "1.10" > "1.9". Leading zeros
// don't count and a missing part is 0, so "1.2" == "01.002.000".
// Returns -1, 0 or 1 as a is lower, the same or higher. A version that isn't
// one or more runs of digits with single dots between them can't be
// compared: *ok is then false and the result 0. ok may be nullptr.
int compareVersions(const std::string& a, const std::string& b, bool* ok) noexcept;

enum class UpdateOutcome {
  Newer,         // a newer release is out: version and contentVersion say which
  UpToDate,      // the store's release is this one, or an older one
  NotOffered,    // the store has a newer one, but its status isn't "available" or it's a prerelease
  NotListed,     // the store has no entry for the title id (404), or it isn't a title id
  BadAnswer,     // another HTTP status, or an entry it can't read
  NoConnection,  // no answer at all
};

struct UpdateCheck {
  UpdateOutcome outcome = UpdateOutcome::BadAnswer;
  // The store's release (Newer, UpToDate, NotOffered), "" otherwise. Only
  // what passed the checks: version is 1-24 of [0-9A-Za-z.+-], contentVersion
  // digits and dots, at most 24 characters.
  std::string version, contentVersion;
  // A few words for the log: what was wrong, the HTTP status or the network
  // error. Never anything else the store sent.
  std::string why;
};

// Reads a store entry against this app's own content version. Newer only
// when content_version is strictly higher, status is "available" and
// prerelease is false. version, content_version, status and prerelease must
// all be there with the right types, and both versions must read; otherwise
// it is BadAnswer, and so is an own version that doesn't read. Never throws.
UpdateCheck readStoreEntry(const std::string& json, const std::string& ourContentVersion) noexcept;

// GETs titleId's entry and reads it (readStoreEntry). The one header is
// "User-Agent: <userAgent>", left out when userAgent is empty or not
// printable ASCII. Only a 200 is read: a 404 is NotListed, any other status
// BadAnswer, no answer (NetworkError) NoConnection. A titleId that isn't one
// is NotListed without a request. Never throws.
UpdateCheck checkForUpdate(HttpClient& http, const std::string& titleId, const std::string& ourContentVersion,
                           const std::string& userAgent) noexcept;

}  // namespace twitch
