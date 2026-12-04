// evo_twitch_progress.cpp - see evo_twitch_progress.h.
//
// State lives in file-scope static storage, placement-new'd on first use and
// never destroyed (as in evo_twitch_settings.cpp). The writer is a detached
// worker per save: it owns a heap copy of the store and the paths,
// serializes the copy, writes the file (evo_twitch_file.h), notes a failure in
// g_write_failed and clears g_writing. The main thread never starts a second
// one while g_writing is set; it marks the save pending and progress_frame()
// starts it once the first is done. progress_save_now() waits for it, then
// writes on the calling thread.
//
// A write that fails leaves the store dirty, so it is written again: by the
// next progress_save(), by progress_save_now(), or by progress_frame() on its
// own after a pause (1 s, doubling up to 30 s). The failure is logged once
// until a write works again.

#include "evo_twitch_progress.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <new>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "evo_boot_log.h"
#include "evo_data_path.h"
#include "evo_jailbreak.h"
#include "evo_twitch_file.h"
#include "twitch/progress.hpp"
#include "twitch/videos.hpp"  // ageText

namespace evo_twitch {

namespace {

constexpr const char* kProgressFile = "twitch_progress.json";
constexpr const char* kProgressTmpFile = "twitch_progress.json.tmp";
constexpr const char* kProgressOldFile = "twitch_progress.json.old";
// 200 entries of a few hundred bytes each; anything much bigger isn't ours.
constexpr size_t kMaxProgressBytes = 1024 * 1024;
constexpr int kContinueMax = 20;
constexpr size_t kWriterStack = 256 * 1024;
constexpr unsigned long long kRetryMs = 1000;  // the first pause before a failed write goes again
constexpr unsigned long long kMaxRetryMs = 30000;

struct State {
  twitch::ProgressStore store;
  std::vector<VideoProgress> entries;  // store's entries, as the app's type
  std::unordered_map<std::string, size_t> index;  // id -> entries[]
  std::vector<VideoProgress> continueList;
  unsigned revision = 0;
  bool loaded = false;   // the file has been read (or tried) once
  bool dirty = false;    // not on the disk yet: changed since the last write began, or that write failed
  bool pending = false;  // a save waits for the writer
  bool inFlight = false; // the writer has a write whose outcome isn't taken yet
  bool failing = false;  // the last write failed (logged once until one works)
  unsigned long long retryAt = 0;  // datafile::nowMs(): progress_frame() writes again then; 0 = not due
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

VideoProgress fromCore(const twitch::WatchProgress& p) {
  VideoProgress v;
  v.id = p.id;
  v.seconds = p.seconds;
  v.duration = p.duration;
  v.updated = p.updated;
  v.title = p.title;
  v.channel = p.channel;
  v.login = p.login;
  v.thumb = p.thumb;
  v.game = p.game;
  v.published = p.published;
  v.type = p.type;
  return v;
}

twitch::WatchProgress toCore(const VideoProgress& v) {
  twitch::WatchProgress p;
  p.id = v.id;
  p.seconds = v.seconds;
  p.duration = v.duration;
  p.updated = v.updated;
  p.title = v.title;
  p.channel = v.channel;
  p.login = v.login;
  p.thumb = v.thumb;
  p.game = v.game;
  p.published = v.published;
  p.type = v.type;
  return p;
}

// The app's copies of the store, after any change to it.
void rebuild(State& s) {
  s.entries.clear();
  s.index.clear();
  for (const twitch::WatchProgress& p : s.store.entries()) {
    s.index[p.id] = s.entries.size();
    s.entries.push_back(fromCore(p));
  }
  s.continueList.clear();
  for (const twitch::WatchProgress& p : s.store.continueWatching(kContinueMax)) s.continueList.push_back(fromCore(p));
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
    snprintf(oldPath, sizeof oldPath, "%s", evo_data_path(kProgressOldFile));
    std::string json;
    datafile::read(evo_data_path(kProgressFile), oldPath, json, kMaxProgressBytes);
    twitch::ProgressStore fromFile = twitch::parseProgress(json);
    // Anything recorded before the sandbox opened is newer than the file.
    for (auto it = s.store.entries().rbegin(); it != s.store.entries().rend(); ++it) fromFile.record(*it);
    s.store = std::move(fromFile);
    rebuild(s);
    if (!s.store.entries().empty())
      evo_log("twitch: %d videos with saved progress", static_cast<int>(s.store.entries().size()));
  } catch (...) {
    evo_log_warn("twitch: could not read %s", kProgressFile);
  }
  return s;
}

long long unixNow() noexcept {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return static_cast<long long>(ts.tv_sec);
}

struct WriteJob {
  twitch::ProgressStore store;  // a copy, serialized on the writer
  bool quiet = false;           // a failure is already logged: don't log this one's details
  char tmpPath[256];
  char finalPath[256];
  char oldPath[256];
};

// A job for the store as it is now, or nullptr when there is no memory.
// Main thread.
WriteJob* makeJob(const State& s) noexcept {
  WriteJob* job = new (std::nothrow) WriteJob();
  if (!job) return nullptr;
  try {
    job->store = s.store;
  } catch (...) {
    delete job;
    return nullptr;
  }
  job->quiet = s.failing;
  // evo_data_path() reuses one buffer: each path is copied out in turn.
  snprintf(job->tmpPath, sizeof job->tmpPath, "%s", evo_data_path(kProgressTmpFile));
  snprintf(job->finalPath, sizeof job->finalPath, "%s", evo_data_path(kProgressFile));
  snprintf(job->oldPath, sizeof job->oldPath, "%s", evo_data_path(kProgressOldFile));
  return job;
}

// Serializes the job's store and saves it (evo_twitch_file.h): a crash, a
// power cut or a full disk leaves the old file or the new one. True when the
// new one is in place. Any thread.
bool writeJob(const WriteJob& job) noexcept {
  std::string text;
  try {
    text = twitch::serializeProgress(job.store);
  } catch (...) {
    if (!job.quiet) evo_log_warn("twitch: could not serialize the watch progress");
    return false;
  }
  return datafile::save(job.tmpPath, job.finalPath, job.oldPath, text, "the watch progress", job.quiet);
}

// The writer thread. Owns the job.
void* writer(void* arg) {
  WriteJob* job = static_cast<WriteJob*>(arg);
  if (!writeJob(*job)) g_write_failed = true;
  delete job;
  g_writing = false;
  return nullptr;
}

// After every write. A failed one leaves the store dirty, to be written again
// by the next progress_save(), progress_save_now(), or progress_frame() once
// the pause is over. Main thread.
void outcome(State& s, bool ok) noexcept {
  if (ok) {
    if (s.failing) evo_log("twitch: saved the watch progress after all");
    s.failing = false;
    s.retryAt = 0;
    s.retryMs = kRetryMs;
    return;
  }
  s.dirty = true;
  if (!s.failing) evo_log_warn("twitch: the watch progress isn't saved yet, trying again");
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

// Starts the writer with the store as it is now. False when it didn't start:
// the store stays dirty, and is tried again after a pause.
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
    evo_log_warn("twitch: could not start the progress writer (rc=%d)", rc);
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

}  // namespace

float progress_fraction(const std::string& id) noexcept {
  try {
    const State& s = state();
    const auto it = s.index.find(id);
    if (it == s.index.end()) return -1.0f;
    const VideoProgress& v = s.entries[it->second];
    if (v.duration <= 0) return -1.0f;
    const float f = static_cast<float>(v.seconds) / static_cast<float>(v.duration);
    return f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f);
  } catch (...) {
    return -1.0f;
  }
}

const VideoProgress* progress_find(const std::string& id) noexcept {
  try {
    const State& s = state();
    const auto it = s.index.find(id);
    return it == s.index.end() ? nullptr : &s.entries[it->second];
  } catch (...) {
    return nullptr;
  }
}

int progress_resume_at(const std::string& id) noexcept {
  try {
    const twitch::WatchProgress* p = state().store.find(id);
    return p ? twitch::resumeAt(*p) : 0;
  } catch (...) {
    return 0;
  }
}

const std::vector<VideoProgress>& progress_continue() noexcept { return state().continueList; }

unsigned progress_revision() noexcept { return state().revision; }

std::string progress_age(const VideoProgress& v) noexcept {
  try {
    return twitch::ageText(v.published, unixNow());
  } catch (...) {
    return std::string();
  }
}

void progress_record(const VideoProgress& e) noexcept {
  try {
    if (e.id.empty()) return;
    State& s = state();
    twitch::WatchProgress p = toCore(e);
    p.updated = unixNow();
    s.store.record(p);
    rebuild(s);
    s.dirty = true;
  } catch (...) {
    evo_log_warn("twitch: could not record the watch progress");
  }
}

void progress_clear() noexcept {
  try {
    State& s = state();
    s.store.clear();
    rebuild(s);
    s.dirty = true;
  } catch (...) {
    evo_log_warn("twitch: could not clear the watch progress");
  }
}

bool progress_save() noexcept {
  try {
    State& s = state();
    collect(s);  // a write that failed is due again
    if (!s.dirty || !evo_jailbreak_is_open()) return false;
    if (g_writing.load()) {
      s.pending = true;
      return true;
    }
    s.pending = false;
    return startWrite(s);
  } catch (...) {
    return false;
  }
}

bool progress_save_now() noexcept {
  try {
    State& s = state();
    // A write under way finishes first: it may hold an older copy, and two
    // writers must never share the .tmp file.
    for (int i = 0; i < 300 && g_writing.load(); ++i) usleep(10 * 1000);
    if (g_writing.load()) {
      evo_log_warn("twitch: the progress writer is still busy after 3 s, not saving again");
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

void progress_frame() noexcept {
  State& s = rawState();
  collect(s);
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

bool progress_saving() noexcept { return g_writing.load() || (g_state && g_state->pending); }

}  // namespace evo_twitch
