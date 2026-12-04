#pragma once
// evo_twitch_file.h - the module's small JSON files in the data folder: the
// settings, the watch history and the watch progress (auth.json keeps its
// own writer, for its mode and its folder sync). Shared between
// evo_twitch_settings.cpp, evo_twitch_history.cpp and evo_twitch_progress.cpp.
//
// A save writes <file>.tmp, checks every write, flushes it to the disk and
// renames it over <file>: a crash, a power cut or a full disk leaves the old
// file or the new one, never half of one. On a file system that won't rename
// over a file, the old one steps aside to <file>.old first and is deleted
// only once the new one is in place (if the new one can't go in, the old one
// comes back). A read that finds no <file> takes <file>.old, which is all a
// save cut short between those two renames leaves.
//
// No state: every function works on what it is given, from any thread.

#include <errno.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#include <string>

#include "evo_boot_log.h"

namespace evo_twitch {
namespace datafile {

// A monotonic clock in milliseconds, for retry pauses.
inline unsigned long long nowMs() noexcept {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<unsigned long long>(ts.tv_sec) * 1000ull + static_cast<unsigned long long>(ts.tv_nsec / 1000000);
}

// `path` into `out`, capped at `cap` bytes. False when it can't be opened
// (errno says why); `out` is then empty. Throws only std::bad_alloc.
inline bool readCapped(const char* path, std::string& out, size_t cap) {
  out.clear();
  FILE* f = fopen(path, "rb");
  if (!f) return false;
  try {
    char buf[4096];
    size_t n;
    while (out.size() < cap && (n = fread(buf, 1, sizeof buf, f)) > 0) {
      const size_t room = cap - out.size();
      out.append(buf, n < room ? n : room);
    }
  } catch (...) {
    fclose(f);
    throw;
  }
  fclose(f);
  return true;
}

// The saved file: `path`, or `oldPath` when there is no `path`. False when
// there is neither; `out` is then empty. Throws only std::bad_alloc.
inline bool read(const char* path, const char* oldPath, std::string& out, size_t cap) {
  if (readCapped(path, out, cap)) return true;
  if (errno != ENOENT) return false;
  return readCapped(oldPath, out, cap);
}

// Moves tmpPath over path. The old file, if the rename won't replace it,
// steps aside to oldPath and goes only once the new one is in place. False,
// with path as it was, when the new one can't be put there.
inline bool replace(const char* tmpPath, const char* path, const char* oldPath) noexcept {
  if (rename(tmpPath, path) == 0) {
    remove(oldPath);  // left by a save cut short, if any: path is newer
    return true;
  }
  const int err = errno;
  if (rename(path, oldPath) != 0) {
    if (errno == ENOENT) {  // nothing was in the way: the first rename failed for its own reason
      errno = err;
      return false;
    }
    remove(oldPath);  // a leftover from a save cut short, older than path
    if (rename(path, oldPath) != 0) {
      errno = err;
      return false;
    }
  }
  if (rename(tmpPath, path) == 0) {
    remove(oldPath);
    return true;
  }
  const int err2 = errno;
  rename(oldPath, path);  // the new one can't go in: the old one comes back
  errno = err2;
  return false;
}

// Writes data to tmpPath (every write checked, flushed to the disk), then
// replace(). True once the new file is in place. On a failure the .tmp file
// goes, and a warning naming `what` is logged unless `quiet` (the callers
// log a failure that keeps coming back only once).
inline bool save(const char* tmpPath, const char* path, const char* oldPath, const std::string& data,
                 const char* what, bool quiet) noexcept {
  FILE* f = fopen(tmpPath, "wb");
  if (!f) {
    if (!quiet) evo_log_warn("twitch: could not open %s to save %s (errno %d)", tmpPath, what, errno);
    return false;
  }
  bool ok = fwrite(data.data(), 1, data.size(), f) == data.size() && fflush(f) == 0;
  // A file system without fsync says EINVAL or ENOTSUP: nothing to do then.
  if (ok && fsync(fileno(f)) != 0 && errno != EINVAL && errno != ENOTSUP && !quiet)
    evo_log_warn("twitch: fsync of %s failed (errno %d)", tmpPath, errno);
  ok = fclose(f) == 0 && ok;
  if (!ok) {
    if (!quiet) evo_log_warn("twitch: short write saving %s to %s", what, tmpPath);
    remove(tmpPath);
    return false;
  }
  if (replace(tmpPath, path, oldPath)) return true;
  if (!quiet) evo_log_warn("twitch: could not move %s to %s (errno %d)", tmpPath, path, errno);
  remove(tmpPath);
  return false;
}

}  // namespace datafile
}  // namespace evo_twitch
