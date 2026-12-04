#include "twitch/update.hpp"

#include <exception>

#include <nlohmann/json.hpp>

#include "twitch/error.hpp"

namespace twitch {

namespace {

constexpr const char* kStoreApps = "https://prosperostore.net/api/v1/apps/";
constexpr std::size_t kMaxVersion = 24;  // longer than any real one; keeps junk out of the log

bool isDigit(char c) { return c >= '0' && c <= '9'; }

// One or more runs of digits with single dots between them.
bool readsAsVersion(const std::string& v) noexcept {
  if (v.empty() || !isDigit(v.front()) || !isDigit(v.back())) return false;
  for (std::size_t i = 0; i < v.size(); ++i) {
    if (isDigit(v[i])) continue;
    if (v[i] != '.' || v[i + 1] == '.') return false;  // a dot is never last, so v[i + 1] exists
  }
  return true;
}

// The part [b, e) of a against [d, f) of b, as whole numbers of any length.
int comparePart(const std::string& a, std::size_t b, std::size_t e, const std::string& c, std::size_t d,
                std::size_t f) noexcept {
  while (b < e && a[b] == '0') ++b;
  while (d < f && c[d] == '0') ++d;
  if (e - b != f - d) return e - b < f - d ? -1 : 1;
  for (; b < e; ++b, ++d)
    if (a[b] != c[d]) return a[b] < c[d] ? -1 : 1;
  return 0;
}

// What people read: 1-24 of [0-9A-Za-z.+-].
bool readsAsName(const std::string& v) noexcept {
  if (v.empty() || v.size() > kMaxVersion) return false;
  for (const char c : v) {
    const bool ok = isDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '+' || c == '-';
    if (!ok) return false;
  }
  return true;
}

// Printable ASCII only: no line break can get into the header.
bool plainHeaderValue(const std::string& v) noexcept {
  for (const char c : v)
    if (c < 0x20 || c > 0x7E) return false;
  return !v.empty();
}

UpdateCheck bad(const char* why) {
  UpdateCheck c;
  c.outcome = UpdateOutcome::BadAnswer;
  c.why = why;
  return c;
}

// A string field, when the entry has it as one.
const nlohmann::json* stringField(const nlohmann::json& j, const char* key) {
  const auto it = j.find(key);
  return it != j.end() && it->is_string() ? &*it : nullptr;
}

UpdateCheck read(const std::string& json, const std::string& ours) {
  if (!readsAsVersion(ours)) return bad("this build's own content version doesn't read");
  const nlohmann::json j = nlohmann::json::parse(json, nullptr, false);
  if (!j.is_object()) return bad("the entry isn't a JSON object");

  const nlohmann::json* content = stringField(j, "content_version");
  if (!content) return bad("no content_version");
  const nlohmann::json* version = stringField(j, "version");
  if (!version) return bad("no version");
  const nlohmann::json* status = stringField(j, "status");
  if (!status) return bad("no status");
  const auto prerelease = j.find("prerelease");
  if (prerelease == j.end() || !prerelease->is_boolean()) return bad("no prerelease");

  UpdateCheck c;
  c.contentVersion = content->get<std::string>();
  c.version = version->get<std::string>();
  if (c.contentVersion.size() > kMaxVersion || !readsAsVersion(c.contentVersion))
    return bad("content_version doesn't read");
  if (!readsAsName(c.version)) return bad("version doesn't read");

  if (compareVersions(c.contentVersion, ours, nullptr) <= 0) {
    c.outcome = UpdateOutcome::UpToDate;
    return c;
  }
  if (status->get<std::string>() != "available") {
    c.outcome = UpdateOutcome::NotOffered;
    c.why = "its status isn't available";
  } else if (prerelease->get<bool>()) {
    c.outcome = UpdateOutcome::NotOffered;
    c.why = "it's a prerelease";
  } else {
    c.outcome = UpdateOutcome::Newer;
  }
  return c;
}

}  // namespace

std::string storeEntryUrl(const std::string& titleId) {
  if (titleId.size() != 9) return std::string();
  for (std::size_t i = 0; i < titleId.size(); ++i) {
    const char c = titleId[i];
    if (i < 4 ? !(c >= 'A' && c <= 'Z') : !isDigit(c)) return std::string();
  }
  return kStoreApps + titleId + ".json";
}

int compareVersions(const std::string& a, const std::string& b, bool* ok) noexcept {
  const bool readable = readsAsVersion(a) && readsAsVersion(b);
  if (ok) *ok = readable;
  if (!readable) return 0;
  // Part by part; once one side runs out, its parts are empty, which is 0.
  std::size_t ia = 0, ib = 0;
  while (ia < a.size() || ib < b.size()) {
    std::size_t ea = a.find('.', ia), eb = b.find('.', ib);
    if (ea == std::string::npos) ea = a.size();
    if (eb == std::string::npos) eb = b.size();
    const int c = comparePart(a, ia, ea, b, ib, eb);
    if (c != 0) return c;
    ia = ea < a.size() ? ea + 1 : a.size();
    ib = eb < b.size() ? eb + 1 : b.size();
  }
  return 0;
}

UpdateCheck readStoreEntry(const std::string& json, const std::string& ourContentVersion) noexcept {
  try {
    return read(json, ourContentVersion);
  } catch (...) {
    // Out of memory, or a JSON value of a type the checks above let through.
    UpdateCheck c;
    c.outcome = UpdateOutcome::BadAnswer;
    return c;
  }
}

UpdateCheck checkForUpdate(HttpClient& http, const std::string& titleId, const std::string& ourContentVersion,
                           const std::string& userAgent) noexcept {
  try {
    HttpRequest request;
    request.url = storeEntryUrl(titleId);
    if (request.url.empty()) {
      UpdateCheck c;
      c.outcome = UpdateOutcome::NotListed;
      c.why = "not a title id";
      return c;
    }
    if (plainHeaderValue(userAgent)) request.headers.emplace_back("User-Agent", userAgent);
    const HttpResponse response = http.send(request);
    if (response.status == 200) return readStoreEntry(response.body, ourContentVersion);
    UpdateCheck c;
    c.outcome = response.status == 404 ? UpdateOutcome::NotListed : UpdateOutcome::BadAnswer;
    c.why = "HTTP " + std::to_string(response.status);
    return c;
  } catch (const NetworkError& e) {
    UpdateCheck c;
    c.outcome = UpdateOutcome::NoConnection;
    try {
      c.why = e.what();
    } catch (...) {
    }
    return c;
  } catch (const std::exception& e) {
    UpdateCheck c;
    c.outcome = UpdateOutcome::BadAnswer;
    try {
      c.why = e.what();
    } catch (...) {
    }
    return c;
  } catch (...) {
    UpdateCheck c;
    c.outcome = UpdateOutcome::BadAnswer;
    return c;
  }
}

}  // namespace twitch
