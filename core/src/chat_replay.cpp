#include "twitch/chat_replay.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <utility>

#include "twitch/error.hpp"
#include "twitch/gql.hpp"
#include "json_helpers.hpp"

// Checked live on 2026-12-04 (anonymous, the web Client-Id) against kaicenat's 2945762113 (a
// busy past broadcast), summit1g's and shroud's highlights and an xqc upload:
//   - video(id){comments(contentOffsetSeconds: N)} gave 50 to 60 comments oldest first, from
//     1 s before N on the busy one (3599 for 3600, the page ending at 3604) and up to 70 s
//     before N on quiet ones (29930 for 30000, ending at 30300). `first` is taken but changes
//     little: 100 still gave 54, 10 gave 8. So it is left out.
//   - every edge had the same cursor, and paging with `after:` fails the integrity check
//     (since 2026-12-03), hence paging by offset.
//   - message.fragments: {text, emote: null} or {text, emote {emoteID}} (emoteID "41" or
//     "emotesv2_..."), the text of an emote being its name; userColor "#2B527E" or null;
//     userBadges often held {setID: "", version: ""}, which is no badge at all.
//   - pageInfo.hasNextPage stayed true up to the last second of a busy video. An offset past
//     the end (20330 of a 20312 s video), and a negative one, answered comments: null with
//     an error "service error" whose path is ["video", "comments"].
//   - an upload answered edges [] with hasNextPage and hasPreviousPage both false.
//   - a made-up id answered video: null.

namespace twitch {
namespace {

const char* const kVideoCommentsQuery =
    "query VideoComments($id: ID!, $offset: Int) { video(id: $id) { owner { id login } "
    "comments(contentOffsetSeconds: $offset) { edges { node { id contentOffsetSeconds "
    "commenter { login displayName } message { fragments { text emote { emoteID } } "
    "userBadges { setID version } userColor } } } pageInfo { hasNextPage hasPreviousPage } } } }";

bool isBlank(const std::string& s) {
  return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c) != 0; });
}

bool boolOr(const nlohmann::json* obj, const char* key) {
  if (!obj || !obj->is_object()) return false;
  auto it = obj->find(key);
  return it != obj->end() && it->is_boolean() && it->get<bool>();
}

// One edge's node, or false when it is no comment to show: no id, no author (a deleted
// account), or no text.
bool parseComment(const nlohmann::json* node, VideoComment& c) {
  c.id = stringOr(node, "id");
  if (c.id.empty()) return false;
  const nlohmann::json* commenter = objectOr(node, "commenter");
  c.login = stringOr(commenter, "login");
  if (c.login.empty()) return false;
  c.displayName = stringOr(commenter, "displayName");
  if (c.displayName.empty()) c.displayName = c.login;
  c.offsetSeconds = intOr(node, "contentOffsetSeconds");

  const nlohmann::json* message = objectOr(node, "message");
  c.color = stringOr(message, "userColor");
  if (message) {
    auto badges = message->find("userBadges");
    if (badges != message->end() && badges->is_array()) {
      for (const auto& b : *badges) {
        Badge badge{stringOr(&b, "setID"), stringOr(&b, "version")};
        if (!badge.set.empty()) c.badges.push_back(std::move(badge));
      }
    }
    auto fragments = message->find("fragments");
    if (fragments != message->end() && fragments->is_array()) {
      for (const auto& f : *fragments) {
        VideoCommentFragment fragment{stringOr(&f, "text"), stringOr(objectOr(&f, "emote"), "emoteID")};
        if (fragment.text.empty()) continue;
        c.fragments.push_back(std::move(fragment));
      }
    }
  }
  return !c.fragments.empty();
}

// Code points in s (UTF-8): every byte that doesn't continue a character.
int codePoints(const std::string& s) {
  int n = 0;
  for (unsigned char b : s)
    if ((b & 0xC0) != 0x80) ++n;
  return n;
}

}  // namespace

VideoCommentPage fetchVideoComments(GqlClient& gql, const std::string& videoId, int offsetSeconds) {
  if (isBlank(videoId)) throw NotFoundError("video not found: " + videoId);
  nlohmann::json data = gql.queryWithOptionalFields(
      kVideoCommentsQuery, nlohmann::json{{"id", videoId}, {"offset", std::max(offsetSeconds, 0)}},
      {"video.comments", "video.owner"});
  if (!data.is_object()) throw ApiError("video missing");
  auto it = data.find("video");
  if (it == data.end()) throw ApiError("video missing");
  if (it->is_null()) throw NotFoundError("video not found: " + videoId);
  if (!it->is_object()) throw ApiError("video has the wrong shape");
  const nlohmann::json& video = *it;

  VideoCommentPage page;
  const nlohmann::json* owner = objectOr(&video, "owner");
  page.ownerId = stringOr(owner, "id");
  page.ownerLogin = stringOr(owner, "login");

  auto comments = video.find("comments");
  if (comments == video.end()) throw ApiError("video.comments missing");
  if (comments->is_null()) {
    page.pastEnd = true;
    return page;
  }
  if (!comments->is_object()) throw ApiError("video.comments has the wrong shape");
  auto edges = comments->find("edges");
  if (edges == comments->end() || !edges->is_array()) throw ApiError("video.comments.edges missing");
  for (const auto& edge : *edges) {
    const nlohmann::json* node = objectOr(&edge, "node");
    if (!node) continue;
    VideoComment c;
    if (parseComment(node, c)) page.comments.push_back(std::move(c));
  }
  std::stable_sort(page.comments.begin(), page.comments.end(),
                   [](const VideoComment& a, const VideoComment& b) { return a.offsetSeconds < b.offsetSeconds; });
  const nlohmann::json* pageInfo = objectOr(&*comments, "pageInfo");
  page.more = boolOr(pageInfo, "hasNextPage");
  page.earlier = boolOr(pageInfo, "hasPreviousPage");
  return page;
}

ChatEvent commentEvent(const VideoComment& comment) {
  ChatEvent e;
  e.kind = ChatEventKind::Message;
  ChatMessage& m = e.message;
  m.id = comment.id;
  m.user = comment.login;
  m.displayName = comment.displayName.empty() ? comment.login : comment.displayName;
  m.color = comment.color;
  m.badges = comment.badges;
  int at = 0;  // code points so far
  for (const VideoCommentFragment& f : comment.fragments) {
    const int n = codePoints(f.text);
    if (!f.emoteId.empty() && n > 0) m.emotes.push_back(EmoteRange{f.emoteId, at, at + n - 1});
    m.text += f.text;
    at += n;
  }
  return e;
}

// ---- ChatReplay ----

ChatReplay::ChatReplay(ChatReplayPacing pacing) : pacing_(pacing) {}

void ChatReplay::reset() {
  const unsigned epoch = epoch_ + 1;  // an answer still out for the old video won't fit
  *this = ChatReplay(pacing_);
  epoch_ = epoch;
}

void ChatReplay::seek() {
  ++epoch_;
  started_ = false;
  ended_ = false;
  next_ = 0;
  lastSeen_ = -1;
  atLastSeen_.clear();
  pending_.clear();
}

bool ChatReplay::setPlayhead(double seconds, bool afterGap) {
  if (!(seconds > 0)) seconds = 0;  // NaN too
  if (!havePlayhead_) {
    havePlayhead_ = true;
    playhead_ = seconds;
    return false;
  }
  const double moved = seconds - playhead_;
  playhead_ = seconds;
  if (moved > pacing_.seekSeconds ||
      (moved < -pacing_.backSeconds && !(afterGap && moved >= -pacing_.resumeBackSeconds))) {
    seek();
    return true;
  }
  return false;
}

bool ChatReplay::nextFetch(unsigned long long nowMs, Request* out) {
  if (!havePlayhead_ || out_ || noReplay_) return false;
  // The playhead as a whole second, kept far from overflowing.
  const int at = static_cast<int>(std::min(std::floor(playhead_), static_cast<double>(INT_MAX / 2)));
  if (ended_) {
    if (playhead_ < static_cast<double>(endAt_) + pacing_.recheckSeconds) return false;
    ended_ = false;
    started_ = false;  // from the playhead again; what was seen stays seen
  }
  if (nowMs < notBefore_) return false;
  int from = at;
  if (started_) {
    if (next_ >= playhead_ + pacing_.aheadSeconds) return false;
    from = next_ < playhead_ - pacing_.seekSeconds ? at : next_;
  }
  out->offsetSeconds = std::max(from, 0);
  out->epoch = epoch_;
  out_ = true;
  outEpoch_ = epoch_;
  notBefore_ = nowMs + pacing_.gapMs;
  return true;
}

void ChatReplay::onPage(const Request& request, const VideoCommentPage& page) {
  if (out_ && request.epoch == outEpoch_) out_ = false;
  if (request.epoch != epoch_) return;
  failures_ = 0;
  started_ = true;
  if (page.comments.empty() && !page.more && !page.earlier && !page.pastEnd && !anyComment_) {
    noReplay_ = true;
    return;
  }
  // Pages overlap: one asked for at an offset starts before it. Everything before the last
  // offset seen came in full with an earlier page; at that offset, only the ids not kept yet
  // are new.
  for (const VideoComment& c : page.comments) {
    anyComment_ = true;
    if (c.offsetSeconds < lastSeen_) continue;
    if (c.offsetSeconds == lastSeen_) {
      if (std::find(atLastSeen_.begin(), atLastSeen_.end(), c.id) != atLastSeen_.end()) continue;
    } else {
      lastSeen_ = c.offsetSeconds;
      atLastSeen_.clear();
    }
    atLastSeen_.push_back(c.id);
    pending_.push_back(c);
  }
  if (page.pastEnd || !page.more) {
    ended_ = true;
    endAt_ = std::max(lastSeen_, request.offsetSeconds);
  } else {
    next_ = lastSeen_ > request.offsetSeconds ? lastSeen_ : request.offsetSeconds + 1;
  }
}

void ChatReplay::onFailure(const Request& request, unsigned long long nowMs) {
  if (out_ && request.epoch == outEpoch_) out_ = false;
  if (request.epoch != epoch_) return;
  ++failures_;
  unsigned long long wait = pacing_.retryMs;
  for (int i = 1; i < failures_ && wait < pacing_.retryMaxMs; ++i) wait *= 2;
  notBefore_ = nowMs + std::min(wait, pacing_.retryMaxMs);
}

void ChatReplay::take(std::vector<VideoComment>& out) {
  out.clear();
  if (!havePlayhead_) return;
  std::size_t due = 0;
  while (due < pending_.size() && pending_[due].offsetSeconds <= playhead_) ++due;
  if (due == 0) return;
  const std::size_t skip = due > pacing_.maxRelease ? due - pacing_.maxRelease : 0;
  out.reserve(due - skip);
  for (std::size_t i = skip; i < due; ++i) out.push_back(std::move(pending_[i]));
  pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(due));
}

}  // namespace twitch
