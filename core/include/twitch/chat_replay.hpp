#pragma once
#include <cstddef>
#include <deque>
#include <string>
#include <vector>

#include "twitch/irc.hpp"  // Badge, ChatEvent

// The chat of a past broadcast, replayed beside it: what Twitch's own player
// shows under a video. Twitch keeps the comments by their offset into the
// video. This header stays clear of the JSON library, like chat_log.hpp.

namespace twitch {

class GqlClient;  // twitch/gql.hpp

// One piece of a comment: plain text, or a Twitch emote (by id) as typed.
struct VideoCommentFragment {
  std::string text;
  std::string emoteId;  // "" for plain text
};

struct VideoComment {
  std::string id;          // Twitch's id for it
  int offsetSeconds = 0;   // when it was written, in seconds into the video
  std::string login;
  std::string displayName;  // the login when Twitch gives none
  std::string color;        // "#RRGGBB", "" when the user never picked one
  std::vector<Badge> badges;
  std::vector<VideoCommentFragment> fragments;
};

// One answer to fetchVideoComments.
struct VideoCommentPage {
  std::vector<VideoComment> comments;  // oldest first
  bool more = false;     // Twitch says there are comments after these (pageInfo.hasNextPage)
  bool earlier = false;  // and before them (hasPreviousPage)
  // Twitch had no comments for this offset at all: it answers that way past the video's end
  // (an error on video.comments, seen live 2026-12-04). comments is then empty.
  bool pastEnd = false;
  std::string ownerId;     // the channel's Twitch user id, "" when Twitch didn't say
  std::string ownerLogin;  // its login, likewise
};

// The comments of a video from about offsetSeconds on, oldest first: about 50, starting a
// little before that offset (a second or two on a busy chat, more on a quiet one). Twitch
// refuses a cursor here (IntegrityCheckFailed since 2026-12-03), so the next page is asked for
// by offset: the last offset seen. A negative offset is asked for as 0. Comments by deleted
// accounts and empty ones are left out, and so are badges Twitch leaves blank. A video with no
// chat replay (an upload, one with replays turned off) answers with none and neither more nor
// earlier. Throws NotFoundError for a video that doesn't exist (and a blank id, with no
// request sent), otherwise like GqlClient::query.
VideoCommentPage fetchVideoComments(GqlClient& gql, const std::string& videoId, int offsetSeconds);

// A comment as a chat line comes in from IRC (ChatEventKind::Message), so a ChatLog takes it
// like any other: its emotes become emote ranges over its text, which ChatLog::apply turns into
// segments (third-party emotes included, when it is given them).
ChatEvent commentEvent(const VideoComment& comment);

// How a ChatReplay paces itself. The defaults are the app's.
struct ChatReplayPacing {
  int aheadSeconds = 25;          // fetch until the comments reach this far past the playhead
  int seekSeconds = 10;           // a jump forward by more than this is a seek
  double backSeconds = 1.0;       // and one back by more than this
  int resumeBackSeconds = 15;     // after a gap (setPlayhead's afterGap), a jump back up to this
                                  // far carries on instead: a quality switch restarts a video at
                                  // the start of its segment, up to 10 s earlier
  int recheckSeconds = 60;        // the end of the comments is looked at again this far on
  unsigned long long gapMs = 1000;        // the least time between two requests
  unsigned long long retryMs = 5000;      // the wait after a failed one, doubling ...
  unsigned long long retryMaxMs = 60000;  // ... up to this
  std::size_t maxRelease = 150;   // the most comments take() hands out at once (the newest)
};

// Drives the chat replay of one video. No threads and no network: its owner tells it the
// playhead every frame, asks what to fetch, runs that request (fetchVideoComments) wherever it
// likes, hands back the answer, and takes the comments the playhead has reached.
//
// Fetching. The first request after a start or a seek asks for the playhead's offset. The next
// asks for the last offset seen; a page that got no further (every comment in it at or before
// the offset asked for, which happens when one second holds more than a page) moves one second
// on, and loses what else that second had. Nothing is asked while the comments already reach
// aheadSeconds past the playhead, so a paused video asks for nothing once it has that much. At
// most one request is out, and a new one goes at least gapMs after the last; after a failure
// the next waits retryMs, then twice that, up to retryMaxMs. Comments are kept once each (by id)
// and in order. When fetching has fallen more than seekSeconds behind the playhead (a slow
// network) it skips to the playhead rather than flood the chat with old lines.
//
// The end. An answer with no comments after the last one seen (Twitch says there are no more,
// or has none past the end) stops the requests until a seek, or until the playhead is
// recheckSeconds past that point, in case it wasn't the end after all.
class ChatReplay {
 public:
  explicit ChatReplay(ChatReplayPacing pacing = ChatReplayPacing());

  // A request it wants made. epoch ties the answer to the start or seek it was made for.
  struct Request {
    int offsetSeconds = 0;
    unsigned epoch = 0;
  };

  // Everything forgotten: for another video.
  void reset();

  // Where the video is now, in seconds. A jump back by more than backSeconds, or forward by more
  // than seekSeconds, is a seek: the comments not handed out yet are dropped, and fetching starts
  // again from the new place (an answer still out for the old one is dropped when it comes).
  // afterGap says the playhead couldn't be read for a while before this (the video restarting
  // for a quality switch): a jump back of up to resumeBackSeconds then carries on where the
  // replay was, and the comments wait until the playhead reaches them again. Returns true for a
  // seek, so the owner can empty the lines it shows. A NaN or negative playhead counts as 0.
  bool setPlayhead(double seconds, bool afterGap = false);

  // The request to make now, if any: true with *out filled in, and from then on it is out until
  // onPage() or onFailure() is called for it. False before the first playhead, while a request
  // is out, while far enough ahead, within gapMs of the last request, while a failure's wait
  // runs, at the end, and for a video with no chat replay. nowMs is any steady clock.
  bool nextFetch(unsigned long long nowMs, Request* out);

  // The answer to the request that is out. One for an older epoch only ends that request.
  void onPage(const Request& request, const VideoCommentPage& page);
  // The request that is out failed (no connection, an odd answer).
  void onFailure(const Request& request, unsigned long long nowMs);

  // The comments the playhead has reached (offset <= playhead), oldest first, moved into out
  // (which is emptied first). At most maxRelease: when more are due, only the newest go.
  void take(std::vector<VideoComment>& out);

  // Twitch has no chat for this video: an answer with no comments, none before and none after,
  // before any comment had come. Kept until reset().
  bool noReplay() const { return noReplay_; }
  // No more requests until a seek (or the recheck).
  bool ended() const { return ended_; }
  // Failed requests in a row; 0 after an answer.
  int failures() const { return failures_; }
  // Comments fetched and not handed out yet.
  std::size_t buffered() const { return pending_.size(); }
  // The last offset the comments fetched for this place reach, -1 before the first answer.
  int fetchedUntil() const { return lastSeen_; }
  bool requestOut() const { return out_; }
  double playhead() const { return playhead_; }

 private:
  void seek();

  ChatReplayPacing pacing_;
  unsigned epoch_ = 0;
  bool havePlayhead_ = false;
  double playhead_ = 0;
  bool out_ = false;          // a request is out
  unsigned outEpoch_ = 0;     // and the epoch it was made for
  bool started_ = false;     // an answer has come for this place
  bool ended_ = false;
  int endAt_ = 0;             // where the end was found
  bool noReplay_ = false;
  bool anyComment_ = false;   // a comment has come for this video
  int next_ = 0;              // the offset the next request asks for, once started_
  int lastSeen_ = -1;         // the highest offset of a comment kept for this place
  std::vector<std::string> atLastSeen_;  // the ids kept at that offset
  std::deque<VideoComment> pending_;     // fetched, not handed out yet, oldest first
  unsigned long long notBefore_ = 0;     // no request before this
  int failures_ = 0;
};

}  // namespace twitch
