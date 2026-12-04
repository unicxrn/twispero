#pragma once
#include <string>
#include <vector>

namespace twitch {

// One quality from the master playlist. Reads both usher shapes: v1 (VIDEO="..." on the
// STREAM-INF, a label in its EXT-X-MEDIA) and v2 (STABLE-VARIANT-ID, IVS-NAME and
// IVS-VARIANT-SOURCE on the STREAM-INF itself).
struct Variant {
  // Stable key: v1's VIDEO="..." (GROUP-ID), e.g. "chunked", "720p60", "720p30"; else v2's
  // STABLE-VARIANT-ID (the source keeps its size there, "1080p60"); else made up from the size
  // and rate ("720p60", "480p30", "360p" with no rate) or "audio_only" for sound-only CODECS.
  std::string name;
  int bandwidth = 0;
  int width = 0;
  int height = 0;
  double fps = 0;
  std::string uri;      // media playlist URL
  // Human name: v1's EXT-X-MEDIA NAME ("1080p60 (source)", "720p"), else v2's IVS-NAME
  // ("1080p60", "480p", "Audio Only"), else the name.
  std::string label;
  // The original-quality rendition: GROUP-ID "chunked", a label containing "(source)", or
  // IVS-VARIANT-SOURCE="source".
  bool source = false;
};

struct Segment {
  long long sequence = 0;
  double duration = 0;
  std::string title;   // "live", "Amazon|123..." (ad), or "" (VOD)
  std::string uri;
  std::string mapUri;  // EXT-X-MAP init segment in effect for this segment ("" if none)
  bool discontinuity = false;
  bool ad = false;     // Twitch-specific: title is set and is not "live"
};

struct MediaPlaylist {
  double targetDuration = 0;
  long long mediaSequence = 0;
  bool hasAdDateRange = false;  // contains CLASS="twitch-stitched-ad"
  bool endList = false;         // VOD / finished stream
  std::vector<Segment> segments;

  bool containsAds() const;
};

// Throws ApiError when the text is not an M3U playlist.
std::vector<Variant> parseMaster(const std::string& text);
MediaPlaylist parseMedia(const std::string& text);

}  // namespace twitch
