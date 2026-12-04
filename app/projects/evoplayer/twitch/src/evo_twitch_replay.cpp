// Chat replay for the Twitch video playing. The contract is in
// evo_twitch_replay.h.
//
//   main thread                                     worker (1)
//   chat_replay_frame(video, playhead)
//     another video    -> log emptied, replay reset,
//                         ++gen
//     result back?     -> its gen current: comments  <--result (g_mx)-- the answer, or
//                         to the replay, badges or                     why it failed
//                         emotes to the view
//     playhead         -> ChatReplay::setPlayhead
//                         (a seek empties the log)
//     due comments     -> into the log
//     worker idle?     -> the replay's next request, --task (g_mx)----> comments (GQL),
//                         else the badges, else the                    badges (GQL), or
//                         next emote list                              one emote list
//
// One task at a time: the main thread hands one over only when the last
// result is back, so a slow answer never piles requests up, and the replay's
// own pacing (twitch::ChatReplay) decides when comments are due. The badges
// and the third-party emotes go in the gaps between. A result for a video
// that has been left (an older gen) only frees the worker.
//
// The emote lists are the worker's: the three global ones are kept for the
// session (a failed one is tried again for the next channel), the channel's
// three for as long as it is the same channel. A task fetches the next list
// not tried yet; after the sixth, the map of them all comes back with it.
//
// File-scope state is trivially constructible, like evo_twitch_chat.cpp: the
// C++ objects are placement-constructed into static storage on first use and
// never destroyed.

#include "evo_twitch_replay.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include <atomic>
#include <deque>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "evo_boot_log.h"
#include "evo_twitch.h"
#include "evo_twitch_data.h"
#include "evo_twitch_internal.h"
#include "twitch/chat_replay.hpp"
#include "twitch/gql.hpp"
#include "twitch/third_party_emotes.hpp"

// The host test (twitch/tests/replay_host_test.sh) builds with shorter waits;
// the app keeps Twitch's pacing (twitch::ChatReplayPacing's defaults).
#ifndef EVO_TWITCH_REPLAY_GAP_MS
#define EVO_TWITCH_REPLAY_GAP_MS 1000
#endif
#ifndef EVO_TWITCH_REPLAY_RETRY_MS
#define EVO_TWITCH_REPLAY_RETRY_MS 5000
#endif
#ifndef EVO_TWITCH_REPLAY_RETRY_MAX_MS
#define EVO_TWITCH_REPLAY_RETRY_MAX_MS 60000
#endif
#ifndef EVO_TWITCH_REPLAY_BADGE_RETRY_MS
#define EVO_TWITCH_REPLAY_BADGE_RETRY_MS 30000
#endif

namespace evo_twitch {
namespace {

constexpr size_t kStackBytes = 2 * 1024 * 1024;  // as the chat service's worker
constexpr size_t kLogLines = 150;                 // as live chat's log
constexpr unsigned long long kBadgeRetryMs = EVO_TWITCH_REPLAY_BADGE_RETRY_MS;
constexpr int kBadgeTries = 2;

const char* const kNoReplay = "This video has no chat replay";
const char* const kNotLoading = "Chat replay didn't load. Trying again";
const char* const kNotInBuild = "Chat replay isn't available in this build";

enum TaskKind : int { kNone, kComments, kBadges, kEmotes };

// What the main thread hands the worker.
struct Task {
  int kind = kNone;
  unsigned gen = 0;
  std::string arg;  // kComments: the video's id; kBadges: the channel's login; kEmotes: its user id
  twitch::ChatReplay::Request request;  // kComments
};

// And what comes back.
struct Result {
  int kind = kNone;
  unsigned gen = 0;
  twitch::ChatReplay::Request request;
  const char* user = nullptr;  // nullptr when it worked, else the sentence for the user
  char why[256] = "";
  twitch::VideoCommentPage page;  // kComments
  twitch::BadgeCatalog badges;    // kBadges
  bool emotesDone = false;        // kEmotes: the last list was tried, the map is in emotes
  twitch::EmoteMap emotes;
};

twitch::ChatReplayPacing pacing() noexcept {
  twitch::ChatReplayPacing p;
  p.gapMs = EVO_TWITCH_REPLAY_GAP_MS;
  p.retryMs = EVO_TWITCH_REPLAY_RETRY_MS;
  p.retryMaxMs = EVO_TWITCH_REPLAY_RETRY_MAX_MS;
  return p;
}

struct State {
  // Shared with the worker, under g_mx.
  Task task;
  bool taskReady = false;
  Result result;
  bool resultReady = false;

  // Main thread only.
  twitch::ChatReplay replay{pacing()};
  twitch::ChatLog* log = nullptr;  // in g_log_storage
  twitch::BadgeCatalog badges;
  twitch::EmoteMap emotes;
  ChatView view;
  std::string video;        // the video replayed, "" before the first
  unsigned gen = 0;         // bumped for every video
  bool busy = false;        // a task is with the worker
  bool started = false;
  bool broken = false;
  bool gap = false;         // a frame named no video since the last playhead
  bool thirdParty = true;   // chat_replay_frame()'s thirdPartyEmotes, last call
  std::string ownerId;      // the channel, from Twitch's first answer
  std::string ownerLogin;
  int badgeTries = 0;
  bool badgesDone = false;
  unsigned long long badgesNotBefore = 0;
  bool emotesDone = false;
  bool noReplaySaid = false;
  std::vector<twitch::VideoComment> due;  // reused every frame
  Task outgoing;                          // reused, built outside the lock
  Result incoming;                        // likewise
};

static_assert(std::is_nothrow_default_constructible<twitch::ChatReplayPacing>::value,
              "the pacing is built on first use and must not throw");
#if defined(_LIBCPP_VERSION)
// The view hands out pointers into State, so building it must not be able to
// fail. ChatReplay holds a deque, which on the console's libc++ owns no
// memory while empty; so does the log (see evo_twitch_chat.cpp).
static_assert(std::is_nothrow_default_constructible<std::deque<twitch::VideoComment>>::value,
              "an empty deque must not allocate on the console");
static_assert(std::is_nothrow_default_constructible<std::deque<twitch::ChatLine>>::value,
              "an empty deque must not allocate on the console");
#endif

pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;  // task, taskReady, result, resultReady
pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;    // a task is ready
std::atomic<bool> g_done{false};                   // a result waits: the frame's cheap check
std::atomic<bool> g_worker_failed{false};          // the worker's exception check failed
alignas(State) unsigned char g_storage[sizeof(State)];
State* g_state = nullptr;
alignas(twitch::ChatLog) unsigned char g_log_storage[sizeof(twitch::ChatLog)];

class Lock {
 public:
  Lock() noexcept { pthread_mutex_lock(&g_mx); }
  ~Lock() { pthread_mutex_unlock(&g_mx); }
  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;
};

// ---- Worker ----

constexpr twitch::EmoteProvider kProviders[] = {twitch::EmoteProvider::SevenTv, twitch::EmoteProvider::Bttv,
                                                twitch::EmoteProvider::Ffz};
constexpr int kProviderCount = 3;
constexpr int kEmoteSteps = 2 * kProviderCount;  // the global lists, then the channel's

const char* providerName(int p) noexcept { return p == 0 ? "7TV" : p == 1 ? "BetterTTV" : "FrankerFaceZ"; }

// The worker's emote lists: step 0-2 the global ones, 3-5 the channel's.
struct EmoteLists {
  std::string owner;  // the channel the 3-5 are for
  bool tried[kEmoteSteps] = {};
  bool have[kEmoteSteps] = {};
  std::vector<twitch::ThirdPartyEmote> lists[kEmoteSteps];
};

// One list for task.arg (a channel's user id): the next not tried yet. After
// the last one, the map of every list there is, the channel's last so its
// names win, and 7TV over BetterTTV over FrankerFaceZ (as live chat does).
void emoteStep(EmoteLists& e, const std::string& owner, Result& r) {
  if (owner != e.owner) {
    e.owner = owner;
    for (int i = 0; i < kEmoteSteps; ++i) {
      if (i >= kProviderCount) {
        e.have[i] = false;
        e.lists[i].clear();
      }
      e.tried[i] = e.have[i];  // a global list that failed gets another go
    }
  }
  int step = 0;
  while (step < kEmoteSteps && e.tried[step]) ++step;
  if (step < kEmoteSteps) {
    e.tried[step] = true;
    const int p = step % kProviderCount;
    const bool global = step < kProviderCount;
    char why[256];
    std::vector<twitch::ThirdPartyEmote> list;
    const char* user = evoTwitchRun(
        [&] { list = twitch::fetchThirdPartyEmotes(evoTwitchHttp(), kProviders[p], global ? "" : owner); }, why,
        sizeof why);
    if (user) {
      evo_log_warn("twitch: replay: no %s %s emotes: %s (%s)", providerName(p), global ? "global" : "channel", user,
                   why);
    } else {
      e.lists[step].swap(list);
      e.have[step] = true;
    }
    ++step;
  }
  while (step < kEmoteSteps && e.tried[step]) ++step;
  if (step < kEmoteSteps) return;
  r.emotesDone = true;
  for (int i = kProviderCount; i-- > 0;)
    if (e.have[i]) r.emotes.add(e.lists[i]);
  for (int i = kEmoteSteps; i-- > kProviderCount;)
    if (e.have[i]) r.emotes.add(e.lists[i]);
  evo_log("twitch: replay: %zu third-party emotes for channel %s", r.emotes.size(), owner.c_str());
}

void run(EmoteLists& emotes, const Task& task, Result& r) noexcept {
  r.kind = task.kind;
  r.gen = task.gen;
  r.request = task.request;
  r.user = evoTwitchRun(
      [&] {
        switch (task.kind) {
          case kComments: {
            twitch::GqlClient gql(evoTwitchHttp());
            r.page = twitch::fetchVideoComments(gql, task.arg, task.request.offsetSeconds);
            break;
          }
          case kBadges: {
            twitch::GqlClient gql(evoTwitchHttp());
            r.badges = twitch::fetchBadges(gql, task.arg);
            break;
          }
          case kEmotes: emoteStep(emotes, task.arg, r); break;
          default: break;
        }
      },
      r.why, sizeof r.why);
}

void* worker(void* arg) noexcept {
  State& s = *static_cast<State*>(arg);
  // Before any core call (evo_twitch_internal.h): without working exceptions
  // this thread can't run the core, the frame says so, and the thread ends.
  if (!evoTwitchWorkerCheck()) {
    g_worker_failed.store(true, std::memory_order_release);
    return nullptr;
  }
  EmoteLists emotes;
  Task task;
  for (;;) {
    {
      Lock lock;
      while (!s.taskReady) pthread_cond_wait(&g_cv, &g_mx);
      std::swap(task, s.task);
      s.taskReady = false;
    }
    Result r;
    run(emotes, task, r);
    {
      Lock lock;
      std::swap(s.result, r);
      s.resultReady = true;
    }
    g_done.store(true, std::memory_order_release);
  }
  return nullptr;
}

// ---- Main thread ----

State& state() noexcept {
  if (!g_state) {
    twitch::ChatLog* log = new (g_log_storage) twitch::ChatLog(kLogLines);
    g_state = new (g_storage) State();
    g_state->log = log;
    g_state->view.log = log;
    g_state->view.badges = &g_state->badges;
    g_state->view.emotes = &g_state->emotes;
  }
  return *g_state;
}

void goBroken(State& s) {
  s.broken = true;
  s.view.state = ChatState::Off;
  if (!s.video.empty()) s.log->addStatus(kNotInBuild);
}

void start(State& s) {
  s.started = true;
  int selftest = evoTwitchSelftestState();
  if (selftest < 0) selftest = evo_twitch_selftest();
  if (selftest != 1) {
    evo_log_error("twitch: replay off because the self-test failed");
    s.broken = true;
    return;
  }
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, kStackBytes);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_t thread;
  const int rc = pthread_create(&thread, &attr, worker, &s);
  pthread_attr_destroy(&attr);
  if (rc != 0) {
    evo_log_error("twitch: replay worker: pthread_create rc=%d", rc);
    s.broken = true;
    return;
  }
  evo_log("twitch: replay service up");
}

// Another video: everything of the last one goes.
void switchTo(State& s, const char* video) {
  std::string id = video;  // allocates first: an exception changes nothing
  s.video.swap(id);
  ++s.gen;
  s.replay.reset();
  s.log->clear();
  s.badges = twitch::BadgeCatalog();
  s.emotes = twitch::EmoteMap();
  s.view.channel.clear();
  s.view.state = s.broken ? ChatState::Off : ChatState::Connecting;
  s.ownerId.clear();
  s.ownerLogin.clear();
  s.badgeTries = 0;
  s.badgesDone = false;
  s.badgesNotBefore = 0;
  s.emotesDone = false;
  s.noReplaySaid = false;
  s.gap = false;
  evo_log("twitch: replay: video %s", s.video.c_str());
  if (s.broken) s.log->addStatus(kNotInBuild);
}

// The worker's answer, for the video replayed now or one left since.
void take(State& s, Result& r) {
  if (r.gen != s.gen) return;  // a video left since: it only freed the worker
  switch (r.kind) {
    case kComments: {
      if (r.user) {
        const int before = s.replay.failures();
        s.replay.onFailure(r.request, data_now_ms());
        const int n = s.replay.failures();
        if (n == before) break;  // a request for a place left since
        if (n == 1 || n % 10 == 0)
          evo_log_warn("twitch: replay: video %s at %d s: %s (%s), %d failed in a row", s.video.c_str(),
                       r.request.offsetSeconds, r.user, r.why, n);
        if (before == 0) s.log->addStatus(kNotLoading);
        s.view.state = ChatState::Retrying;
        break;
      }
      if (s.ownerLogin.empty() && !r.page.ownerLogin.empty()) {
        s.ownerLogin = r.page.ownerLogin;
        s.ownerId = r.page.ownerId;
        s.view.channel = s.ownerLogin;
      }
      s.replay.onPage(r.request, r.page);
      s.view.state = ChatState::Live;
      if (s.replay.noReplay() && !s.noReplaySaid) {
        s.noReplaySaid = true;
        evo_log("twitch: replay: video %s has no chat replay", s.video.c_str());
        s.log->addStatus(kNoReplay);
      }
      break;
    }
    case kBadges:
      if (r.user) {
        evo_log_warn("twitch: replay: no badge pictures for %s: %s (%s)%s", s.ownerLogin.c_str(), r.user, r.why,
                     s.badgeTries < kBadgeTries ? ", trying again later" : "");
        s.badgesNotBefore = data_now_ms() + kBadgeRetryMs;
      } else {
        s.badges = std::move(r.badges);
        s.badgesDone = true;
      }
      break;
    case kEmotes:
      if (r.emotesDone) {
        s.emotes = std::move(r.emotes);
        s.emotesDone = true;
      }
      break;
    default: break;
  }
}

// The worker's result, if one is back.
void collect(State& s) {
  if (!g_done.load(std::memory_order_acquire)) return;
  Result& r = s.incoming;
  {
    Lock lock;
    if (!s.resultReady) return;
    std::swap(r, s.result);
    s.resultReady = false;
    g_done.store(false, std::memory_order_release);
  }
  s.busy = false;
  take(s, r);
  r = Result();  // the page's comments go now, not with the next result
}

// The next task, if the worker is free and something is due: the comments
// first, then the badges, then the emote lists.
void schedule(State& s, unsigned long long now) {
  if (s.busy || s.broken) return;
  Task& t = s.outgoing;
  twitch::ChatReplay::Request request;
  if (s.replay.nextFetch(now, &request)) {
    t.kind = kComments;
    t.arg = s.video;
    t.request = request;
  } else if (!s.badgesDone && !s.ownerLogin.empty() && s.badgeTries < kBadgeTries && now >= s.badgesNotBefore) {
    ++s.badgeTries;
    t.kind = kBadges;
    t.arg = s.ownerLogin;
  } else if (s.thirdParty && !s.emotesDone && !s.ownerId.empty()) {
    t.kind = kEmotes;
    t.arg = s.ownerId;
  } else {
    return;
  }
  t.gen = s.gen;
  {
    Lock lock;
    std::swap(s.task, t);
    s.taskReady = true;
    pthread_cond_signal(&g_cv);
  }
  s.busy = true;
}

void frame(State& s, const char* video, double playhead, bool thirdParty) {
  s.thirdParty = thirdParty;
  const bool named = video && video[0];
  if (named && !s.started) start(s);
  if (!s.broken && g_worker_failed.load(std::memory_order_acquire)) {
    evo_log_error("twitch: replay off: the worker can't run the core");
    goBroken(s);
  }
  collect(s);
  if (!named) {
    s.gap = true;
    return;
  }
  if (s.video != video) switchTo(s, video);
  if (s.broken) return;

  if (playhead >= 0) {
    if (s.replay.setPlayhead(playhead, s.gap)) {
      s.log->clear();
      if (s.replay.noReplay()) s.log->addStatus(kNoReplay);
    }
    s.gap = false;
  }
  s.replay.take(s.due);
  for (const twitch::VideoComment& c : s.due) s.log->apply(twitch::commentEvent(c), s.thirdParty ? &s.emotes : nullptr);
  s.due.clear();
  schedule(s, data_now_ms());
}

}  // namespace

void chat_replay_frame(const char* videoId, double playhead, bool thirdPartyEmotes) noexcept {
  try {
    frame(state(), videoId, playhead, thirdPartyEmotes);
  } catch (...) {
    evo_log_error("twitch: replay: frame failed");
  }
}

const ChatView& chat_replay_view() noexcept { return state().view; }

}  // namespace evo_twitch
