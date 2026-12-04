// evo_twitch_history.cpp - see evo_twitch_history.h.
//
// State lives in file-scope static storage, placement-new'd on first use and
// never destroyed (as in evo_twitch_progress.cpp). The writer is a detached
// worker per save: it owns a heap copy of the history and the paths,
// serializes the copy, writes the file (evo_twitch_file.h), notes a failure in
// g_write_failed and clears g_writing. The main thread never starts a second
// one while g_writing is set; it marks the save pending and history_frame()
// starts it once the first is done. history_save_now() waits for it, then
// writes on the calling thread.
//
// A write that fails leaves the history dirty, so it is written again: by the
// next change, by history_save_now(), or by history_frame() on its own after a
// pause (1 s, doubling up to 30 s). The failure is logged once until a write
// works again.

#include "evo_twitch_history.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "evo_boot_log.h"
#include "evo_data_path.h"
#include "evo_jailbreak.h"
#include "evo_twitch_file.h"
#include "twitch/history.hpp"

namespace evo_twitch {

namespace {

constexpr const char* kHistoryFile = "twitch_history.json";
constexpr const char* kHistoryTmpFile = "twitch_history.json.tmp";
constexpr const char* kHistoryOldFile = "twitch_history.json.old";
// 30 channels and 8 searches of a few hundred bytes each; anything much
// bigger isn't ours.
constexpr size_t kMaxHistoryBytes = 256 * 1024;
constexpr size_t kWriterStack = 256 * 1024;
constexpr unsigned long long kRetryMs = 1000;  // the first pause before a failed write goes again
constexpr unsigned long long kMaxRetryMs = 30000;

struct State {
  twitch::WatchHistory history;
  std::vector<HistoryChannel> channels;  // history's, as the app's type
  std::vector<std::string> searches;
  unsigned revision = 0;
  bool loaded = false;   // the file has been read (or tried) once
  bool dirty = false;    // not on the disk yet: changed since the last write began, or that write failed
  bool pending = false;  // a save waits for the writer
  bool inFlight = false; // the writer has a write whose outcome isn't taken yet
  bool failing = false;  // the last write failed (logged once until one works)
  unsigned long long retryAt = 0;  // datafile::nowMs(): history_frame() writes again then; 0 = not due
  unsigned long long retryMs = kRetryMs;
};

alignas(State) unsigned char g_storage[sizeof(State)];
State* g_state = nullptr;
std::atomic<bool> g_writing{false};
std::atomic<bool> g_write_failed{false};  // set by the writer before it clears g_writing

State& rawState() noexcept {
  if (!g_state) g_state = new (g_storage) State();
  return *g_state;
}

// The app's copies of the history, after any change to it.
void rebuild(State& s) {
  s.channels.clear();
  for (const twitch::WatchedChannel& c : s.history.channels()) {
    HistoryChannel h;
    h.login = c.login;
    h.name = c.displayName;
    h.avatarUrl = c.avatarUrl;
    h.watched = c.watched;
    s.channels.push_back(std::move(h));
  }
  s.searches = s.history.searches();
  ++s.revision;
}

// The state, with the file read first if that is due.
State& state() noexcept {
  State& s = rawState();
  if (s.loaded || !evo_jailbreak_is_open()) return s;
  s.loaded = true;
  try {
    // evo_data_path() reuses one buffer: each path is copied out in turn.
    char oldPath[256];
    snprintf(oldPath, sizeof oldPath, "%s", evo_data_path(kHistoryOldFile));
    std::string json;
    datafile::read(evo_data_path(kHistoryFile), oldPath, json, kMaxHistoryBytes);
    twitch::WatchHistory fromFile = twitch::parseHistory(json);
    // Anything recorded before the sandbox opened is newer than the file.
    const std::vector<twitch::WatchedChannel>& early = s.history.channels();
    for (auto it = early.rbegin(); it != early.rend(); ++it) fromFile.recordChannel(*it);
    const std::vector<std::string>& searches = s.history.searches();
    for (auto it = searches.rbegin(); it != searches.rend(); ++it) fromFile.recordSearch(*it);
    s.history = std::move(fromFile);
    rebuild(s);
    if (!s.history.channels().empty() || !s.history.searches().empty())
      evo_log("twitch: history has %d channels and %d searches", static_cast<int>(s.history.channels().size()),
              static_cast<int>(s.history.searches().size()));
  } catch (...) {
    evo_log_warn("twitch: could not read %s", kHistoryFile);
  }
  return s;
}

long long unixNow() noexcept {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return static_cast<long long>(ts.tv_sec);
}

struct WriteJob {
  twitch::WatchHistory history;  // a copy, serialized on the writer
  bool quiet = false;            // a failure is already logged: don't log this one's details
  char tmpPath[256];
  char finalPath[256];
  char oldPath[256];
};

// A job for the history as it is now, or nullptr when there is no memory.
// Main thread.
WriteJob* makeJob(const State& s) noexcept {
  WriteJob* job = new (std::nothrow) WriteJob();
  if (!job) return nullptr;
  try {
    job->history = s.history;
  } catch (...) {
    delete job;
    return nullptr;
  }
  job->quiet = s.failing;
  // evo_data_path() reuses one buffer: each path is copied out in turn.
  snprintf(job->tmpPath, sizeof job->tmpPath, "%s", evo_data_path(kHistoryTmpFile));
  snprintf(job->finalPath, sizeof job->finalPath, "%s", evo_data_path(kHistoryFile));
  snprintf(job->oldPath, sizeof job->oldPath, "%s", evo_data_path(kHistoryOldFile));
  return job;
}

// Serializes the job's history and saves it (evo_twitch_file.h): a crash, a
// power cut or a full disk leaves the old file or the new one. True when the
// new one is in place. Any thread.
bool writeJob(const WriteJob& job) noexcept {
  std::string text;
  try {
    text = twitch::serializeHistory(job.history);
  } catch (...) {
    if (!job.quiet) evo_log_warn("twitch: could not serialize the watch history");
    return false;
  }
  return datafile::save(job.tmpPath, job.finalPath, job.oldPath, text, "the watch history", job.quiet);
}

// The writer thread. Owns the job.
void* writer(void* arg) {
  WriteJob* job = static_cast<WriteJob*>(arg);
  if (!writeJob(*job)) g_write_failed = true;
  delete job;
  g_writing = false;
  return nullptr;
}

// After every write. A failed one leaves the history dirty, to be written
// again by the next change, history_save_now(), or history_frame() once the
// pause is over. Main thread.
void outcome(State& s, bool ok) noexcept {
  if (ok) {
    if (s.failing) evo_log("twitch: saved the watch history after all");
    s.failing = false;
    s.retryAt = 0;
    s.retryMs = kRetryMs;
    return;
  }
  s.dirty = true;
  if (!s.failing) evo_log_warn("twitch: the watch history isn't saved yet, trying again");
  s.failing = true;
  s.retryAt = datafile::nowMs() + s.retryMs;
  s.retryMs = s.retryMs * 2 > kMaxRetryMs ? kMaxRetryMs : s.retryMs * 2;
}

// The outcome of the writer's last write, once it is done. Main thread.
void collect(State& s) noexcept {
  if (!s.inFlight || g_writing.load()) return;
  s.inFlight = false;
  outcome(s, !g_write_failed.exchange(false));
}

// Starts the writer with the history as it is now. False when it didn't
// start: the history stays dirty, and is tried again after a pause.
bool startWrite(State& s) {
  collect(s);
  WriteJob* job = makeJob(s);
  if (!job) {
    outcome(s, false);
    return false;
  }
  g_writing = true;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, kWriterStack);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_t thread;
  const int rc = pthread_create(&thread, &attr, writer, job);
  pthread_attr_destroy(&attr);
  if (rc != 0) {
    evo_log_warn("twitch: could not start the history writer (rc=%d)", rc);
    delete job;
    g_writing = false;
    outcome(s, false);
    return false;
  }
  s.dirty = false;
  s.inFlight = true;
  s.retryAt = 0;
  return true;
}

// A change was made: the app's copies follow, and the file is written (now,
// or once the writer is free; before the sandbox opens it waits for the read).
void changed(State& s) {
  rebuild(s);
  s.dirty = true;
  if (!evo_jailbreak_is_open()) return;
  if (g_writing.load()) {
    s.pending = true;
    return;
  }
  s.pending = false;
  startWrite(s);
}

}  // namespace

const std::vector<HistoryChannel>& history_channels() noexcept { return state().channels; }

const std::vector<std::string>& history_searches() noexcept { return state().searches; }

unsigned history_revision() noexcept { return state().revision; }

void history_record_channel(const std::string& login, const std::string& name,
                            const std::string& avatarUrl) noexcept {
  try {
    State& s = state();
    twitch::WatchedChannel c;
    c.login = login;
    c.displayName = name;
    c.avatarUrl = avatarUrl;
    c.watched = unixNow();
    s.history.recordChannel(c);
    changed(s);
  } catch (...) {
    evo_log_warn("twitch: could not record a channel in the history");
  }
}

void history_record_search(const std::string& query) noexcept {
  try {
    State& s = state();
    s.history.recordSearch(query);
    changed(s);
  } catch (...) {
    evo_log_warn("twitch: could not record a search in the history");
  }
}

void history_remove_search(const std::string& query) noexcept {
  try {
    State& s = state();
    if (s.history.removeSearch(query)) changed(s);
  } catch (...) {
    evo_log_warn("twitch: could not remove a search from the history");
  }
}

void history_clear_channels() noexcept {
  try {
    State& s = state();
    s.history.clearChannels();
    changed(s);
    evo_log("twitch: watch history cleared");
  } catch (...) {
    evo_log_warn("twitch: could not clear the watch history");
  }
}

bool history_save_now() noexcept {
  try {
    State& s = state();
    // A write under way finishes first: it may hold an older copy, and two
    // writers must never share the .tmp file.
    for (int i = 0; i < 300 && g_writing.load(); ++i) usleep(10 * 1000);
    if (g_writing.load()) {
      evo_log_warn("twitch: the history writer is still busy after 3 s, not saving again");
      return false;
    }
    collect(s);  // a write that failed is written here
    s.pending = false;
    if (!s.dirty || !evo_jailbreak_is_open()) return false;
    WriteJob* job = makeJob(s);
    if (!job) return false;
    s.dirty = false;
    const bool ok = writeJob(*job);
    delete job;
    outcome(s, ok);
    return ok;
  } catch (...) {
    return false;
  }
}

void history_frame() noexcept {
  State& s = rawState();
  collect(s);
  // A change made before the sandbox opened waits for the file's read (the
  // first ask once it is open) and is written then.
  if (s.dirty && !s.loaded && evo_jailbreak_is_open()) {
    state();
    s.pending = true;
  }
  // A write that failed goes again once its pause is over.
  if (s.retryAt != 0 && datafile::nowMs() >= s.retryAt) {
    s.retryAt = 0;
    if (s.dirty) s.pending = true;
  }
  if (!s.pending || g_writing.load()) return;
  s.pending = false;
  try {
    if (s.dirty) startWrite(s);
  } catch (...) {
  }
}

bool history_saving() noexcept { return g_writing.load() || (g_state && g_state->pending); }

}  // namespace evo_twitch
