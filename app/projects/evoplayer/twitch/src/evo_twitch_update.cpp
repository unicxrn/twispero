// The update check. The contract is in evo_twitch_update.h.
//
//   main thread                                  the check's thread (one, once)
//   update_start()   who this build is
//   update_frame()
//     20 s on, settings read, switch on
//                    -> Ask (heap) ------------>  twitch::checkForUpdate(), over
//                                                 verified TLS
//                       g_answered (release) <--  the result, in the Ask
//     g_answered     -> the log line; a newer
//                       release's version and
//                       its notice; Ask deleted
//
// The Ask is the thread's only link to the rest: the main thread fills it in
// before the thread starts and touches it again only after g_answered, so
// nothing else is shared. The thread is detached and ends with the request.
//
// Every piece of file-scope state is trivially constructible (EVO keeps static
// initialization trivial and never tears objects down at exit): the build's
// own strings and the newer version are fixed char arrays.

#include "evo_twitch_update.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <atomic>
#include <string>

#include "evo_boot_log.h"
#include "evo_twitch_internal.h"
#include "evo_twitch_settings.h"
#include "twitch/update.hpp"

namespace evo_twitch {
namespace {

constexpr size_t kStackBytes = 2 * 1024 * 1024;  // TLS on it, as on the data service's workers
// From update_start() to the request: the start-up's own requests (Home, the
// login) go first. update_host_test.sh makes it shorter.
#ifndef EVO_TWITCH_UPDATE_DELAY_MS
#define EVO_TWITCH_UPDATE_DELAY_MS 20000
#endif
constexpr unsigned long long kDelayMs = EVO_TWITCH_UPDATE_DELAY_MS;

enum Phase : int { kNotStarted, kWaiting, kAsking, kDone };

// What the thread is given and fills in.
struct Ask {
  std::string titleId, contentVersion, userAgent;  // fixed before the thread starts
  twitch::UpdateCheck result;                      // the thread's
};

// Main thread only.
int g_phase = kNotStarted;
unsigned long long g_startMs = 0;  // update_start(), on monoMs()'s clock
unsigned long long g_askedMs = 0;  // when the request went out
bool g_offLogged = false;          // "off in Settings" is in the log
char g_name[64];
char g_version[32];
char g_titleId[16];
char g_contentVersion[32];
char g_newer[32];        // the newer release's version, "" when none
bool g_notice = false;   // its notice waits to be taken
Ask* g_ask = nullptr;    // while kAsking

std::atomic<bool> g_answered{false};  // the thread is done with g_ask

unsigned long long monoMs() noexcept {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<unsigned long long>(ts.tv_sec) * 1000ull +
         static_cast<unsigned long long>(ts.tv_nsec / 1000000);
}

void copyTo(char* dst, size_t cap, const char* src) noexcept { snprintf(dst, cap, "%s", src ? src : ""); }

void* run(void* arg) {
  Ask* ask = static_cast<Ask*>(arg);
  // Before any core call (evo_twitch_internal.h).
  if (evoTwitchWorkerCheck()) {
    ask->result =
        twitch::checkForUpdate(evoTwitchHttpVerified(), ask->titleId, ask->contentVersion, ask->userAgent);
  } else {
    try {
      ask->result.why = "this thread's exception check failed";
    } catch (...) {
    }
  }
  g_answered.store(true, std::memory_order_release);
  return nullptr;
}

// Starts the request on its own thread. False when it couldn't (logged).
bool ask() {
  Ask* a = new Ask();
  try {
    a->titleId = g_titleId;
    a->contentVersion = g_contentVersion;
    a->userAgent = std::string(g_name) + "/" + g_version;
  } catch (...) {
    delete a;
    throw;
  }
  g_answered.store(false, std::memory_order_relaxed);
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, kStackBytes);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_t thread;
  const int rc = pthread_create(&thread, &attr, run, a);
  pthread_attr_destroy(&attr);
  if (rc != 0) {
    evo_log_error("twitch: update check: pthread_create rc=%d, no check this run", rc);
    delete a;
    return false;
  }
  g_ask = a;
  g_askedMs = monoMs();
  return true;
}

// Due: the wait is over and the user's choice is known and on.
void maybeAsk() {
  if (monoMs() - g_startMs < kDelayMs) return;
  // Before the file is read, settings() is only the defaults (on).
  if (!settings_read()) return;
  if (!settings().checkForUpdates) {
    if (!g_offLogged) evo_log("twitch: update check: off in Settings");
    g_offLogged = true;
    return;  // asks if it's turned on later in the run
  }
  g_phase = ask() ? kAsking : kDone;
}

// The answer is back: one line for the log, and a newer release for About
// and the notice.
void take() {
  Ask* a = g_ask;
  g_ask = nullptr;
  g_phase = kDone;
  const twitch::UpdateCheck& r = a->result;
  const unsigned long long ms = monoMs() - g_askedMs;
  const char* why = r.why.c_str();
  switch (r.outcome) {
    case twitch::UpdateOutcome::Newer:
      copyTo(g_newer, sizeof g_newer, r.version.c_str());
      g_notice = g_newer[0] != '\0';
      evo_log("twitch: update check: %s is out (content %s, this build %s), %llu ms", r.version.c_str(),
              r.contentVersion.c_str(), g_contentVersion, ms);
      break;
    case twitch::UpdateOutcome::UpToDate:
      evo_log("twitch: update check: up to date (the store has %s, content %s), %llu ms", r.version.c_str(),
              r.contentVersion.c_str(), ms);
      break;
    case twitch::UpdateOutcome::NotOffered:
      evo_log("twitch: update check: the store's %s isn't offered yet (%s), %llu ms", r.version.c_str(), why, ms);
      break;
    case twitch::UpdateOutcome::NotListed:
      evo_log("twitch: update check: %s isn't in the store (%s), %llu ms", g_titleId, why, ms);
      break;
    case twitch::UpdateOutcome::NoConnection:
      evo_log("twitch: update check: no answer from the store (%s), %llu ms", why, ms);
      break;
    default:
      evo_log("twitch: update check: the store's answer didn't read (%s), %llu ms", why, ms);
      break;
  }
  delete a;
}

}  // namespace

void update_start(const char* name, const char* version, const char* titleId, const char* contentVersion) noexcept {
  if (g_phase != kNotStarted) return;
  copyTo(g_name, sizeof g_name, name);
  copyTo(g_version, sizeof g_version, version);
  copyTo(g_titleId, sizeof g_titleId, titleId);
  copyTo(g_contentVersion, sizeof g_contentVersion, contentVersion);
  g_startMs = monoMs();
  g_phase = kWaiting;
}

void update_frame() noexcept {
  try {
    if (g_phase == kWaiting)
      maybeAsk();
    else if (g_phase == kAsking && g_answered.load(std::memory_order_acquire))
      take();
  } catch (...) {
    // Out of memory before the request went out: no check this run.
    if (g_phase == kWaiting) g_phase = kDone;
    evo_log_error("twitch: update check: failed with an exception");
  }
}

const char* update_available() noexcept { return g_newer; }

bool update_take_notice(std::string* headline, std::string* detail) noexcept {
  if (!g_notice) return false;
  try {
    *headline = std::string(g_name) + " " + g_newer + " is out";
    *detail = "Get it from the homebrew store";
  } catch (...) {
    return false;  // out of memory: kept for the next call
  }
  g_notice = false;
  return true;
}

}  // namespace evo_twitch
