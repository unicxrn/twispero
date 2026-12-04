# Changelog

What changed in each release of Twispero. The newest is at the top.

## 1.2.0 (beta 1)

Chat replay and chapters on past broadcasts, an update check, and fixes for flickering on 120 Hz TVs and for channel video lists that stopped at 30.

### Added

- Chat replay on past broadcasts and highlights. R1 puts it next to the video or over it, like live chat, and it follows the video when you skip. It starts once a broadcast has ended.
- Chapters on past broadcasts that changed games. L1 lists them, X jumps to one, and the controls show the game you're in.
- An update check. Once per launch the app asks the homebrew store whether a newer version is out, and says so in a note and on the About screen. Settings > Twitch can turn it off.

### Fixed

- Flickering on 120 Hz TVs with VRR on, including "Use VRR in unsupported games" (#4). The app no longer asks for VRR. Thanks to hbashton for reporting it.
- A channel's Videos and Clips tabs stopped at 30 with "Twitch didn't answer as expected". Twitch no longer lets apps load the next page, so the app loads the latest 100 at once.
- With 720p as the default quality, channels that only offer 720p60 played at 480p. They play at 720p60 now.
- A stream or video Twitch won't play now says why, such as not being available in your region or being for subscribers only.
- A channel page failed as a whole when Twitch couldn't send one detail, like the follower count.
- Logged out, Up and Down in the player paused chat for 30 seconds. Now they don't, and L1 says to log in.
- "Chat paused" showed when nothing was paused, and "Back online" could show at the start of the next stream.
- A reply that failed to send came back as a plain message. Triangle brings it back as the same reply now.
- "Message not sent" could give the wrong reason if the chat's mode changed in the meantime.
- Settings, watch history and progress could be lost after a crash or with a full disk. They're saved safely now, and a save that fails is tried again.
- Without the jailbreak's storage access, the login screen said "Checking" forever. It now says what's wrong, and so do Settings and Following.

## 1.1.0

A live picture on Home, a stream language filter and chat replies, plus fixes for a crash when closing from the PS button menu and for sound and picture going out of sync.

### Added

- Home's top stream plays live in its picture, without sound. Press X to watch it. It stops after 90 seconds without a button press, and Settings > Twitch can turn it off.
- Pick a stream language with L1 and R1 on Browse or on a category's Live tab. Home's Popular now row and every category's live streams follow it.
- Reply to a chat message. L1 pauses chat on the newest message, Up and Down pick another one, and L1 again opens the keyboard. This needs a Twitch login.
- Audio only for live streams in the quality menu (R2), as videos already had

### Fixed

- Closing the app from the PS button menu while something played could crash the console. The app now stops drawing the moment the PS5 takes over, which happens before the close goes through.
- Audio and video drifting apart after the stream buffers on a slow connection (#1). Thanks to jumboz95 for reporting it.
- A blank line on Home, channel pages and the player when a title is all Japanese, Korean or Chinese. The app still can't show those characters, so it skips the line now.
- Twitch's "processing" picture on a past broadcast that's still being recorded. It shows the live picture now.

## 1.0.0

The first release. Please report anything that breaks, and say which firmware you're on.

### Watch

- Live streams, past broadcasts, highlights, uploads and clips, on the PS5's own video decoder
- Pick the quality with R2, from source down to audio only, and set a default in Settings
- Skip 10 seconds with Left and Right in videos and clips, or hold to scrub
- Videos pick up where you stopped, and Home has a Continue watching row
- Home, Browse, categories, Search with your recent searches, and channel pages with uptime, tags, the schedule, videos and clips

### Chat

- Chat next to the video, over it, or off (R1)
- Emotes, badges and name colours, plus 7TV, BetterTTV and FrankerFaceZ emotes
- Replies, a tint on lines that mention you, and a note when slow mode or subscribers-only chat turns on
- Three text sizes

### With a Twitch login

- Log in with a code or a QR code on twitch.tv/activate
- Your followed channels, and a Following row on Home while any of them is live
- A note when a channel you follow goes live
- Send chat messages with the PS5 keyboard
- Clip a live stream with Square, then scan the QR code to see the clip

### Known issues

- Channel points, and following or unfollowing a channel, aren't possible; Twitch only allows them in its own apps
- No chat replay on videos
- If Twitch plays an ad, the picture can freeze until the stream comes back
- Emoji and Chinese, Japanese and Korean characters are left out of names and titles
- Only tested on firmware 13.60

### Install

Unzip PPSA99474.zip, copy the PPSA99474 folder to /data/homebrew on the console, and start the new tile once ShadowMount+ has picked it up. You need a jailbroken PS5 with etaHEN, kstuff and ShadowMount+. The README.txt in the folder has the details.
