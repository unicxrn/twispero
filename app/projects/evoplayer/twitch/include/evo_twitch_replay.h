#pragma once
// evo_twitch_replay.h - the chat of a Twitch video, replayed beside it.
//
// While a Twitch past broadcast, highlight or upload plays (not a clip, and
// not a broadcast still being recorded) with chat on, Application hands
// chat_replay_frame() the video's id and the playhead every frame. A worker
// thread of this file's own asks Twitch for the comments around the playhead
// (twitch::fetchVideoComments), paced by twitch::ChatReplay: from the playhead
// to about 25 s past it, at most one request a second, and nothing while that
// much is in hand, so a paused video asks for nothing. Between those it
// fetches the channel's badge pictures and, with the setting on, its 7TV,
// BetterTTV and FrankerFaceZ emotes (one list per request). The channel comes
// from Twitch's first answer. chat_replay_frame() moves each comment into the
// log once the playhead reaches it, as a chat line like the live ones
// (twitch::commentEvent), so the player draws chat_replay_view() exactly as
// it draws chat_view().
//
// Seeks. A jump back, or forward by more than 10 s, empties the log, and the
// comments come again from the new place, those of the second or so before it
// at once. A gap (frames that name no video: the launcher restarting it for a
// quality switch, chat turned off for a while) followed by a jump back of up
// to 15 s carries on instead: the lines stay and the next ones wait until the
// playhead reaches them again. A playhead that can't be read (the video
// opening, a scrub or a seek under way) holds everything as it is.
//
// What the log says on its own: "This video has no chat replay" when Twitch
// has none for it (an upload, a channel that turned replays off), and "Chat
// replay didn't load. Trying again" after the first of a run of failed
// requests, which are tried again after 5 s, then 10, up to a minute.
//
// Threads: main thread only; the worker is internal.

#include "evo_twitch_chat.h"  // ChatView

namespace evo_twitch {

// Once per frame. videoId: the Twitch video to replay the chat of, or
// nullptr / "" when there is none this frame (another source, chat off, the
// launcher inside the controller): the replay then holds still, keeps its
// lines and asks for nothing. Another id empties the log and starts over.
// playhead: the video's position in seconds, negative when it can't be read
// this frame (Application gives it only while the video plays or is
// paused). thirdPartyEmotes is the setting of that name. The worker is
// spawned on the first call that names a video; if the self-test failed, or
// the worker can't run the core, the log says "Chat replay isn't available in
// this build".
void chat_replay_frame(const char* videoId, double playhead, bool thirdPartyEmotes = true) noexcept;

// The replay's log, badge pictures and emotes, for the player's chat panel.
// The same object for the life of the app, its contents changing only inside
// chat_replay_frame(). channel is the video's channel (its login) once Twitch
// has named it; state is Connecting until the first answer, Retrying while
// requests fail, Live otherwise, and Off when the replay can't run.
const ChatView& chat_replay_view() noexcept;

}  // namespace evo_twitch
