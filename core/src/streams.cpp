#include "twitch/streams.hpp"

#include <algorithm>

#include "twitch/browse.hpp"
#include "twitch/error.hpp"
#include "json_helpers.hpp"

namespace twitch {

// The query in two halves, split where a language filter goes; the plain
// one is the two together.
#define TOP_STREAMS_HEAD "query TopStreams($first: Int!) { streams(first: $first"
#define TOP_STREAMS_TAIL                                                   \
  ") { edges { node { "                                                    \
  "id title viewersCount previewImageURL(width: 440, height: 248) "        \
  "broadcaster { login displayName } game { name } } } } }"

const char* const kTopStreamsQuery = TOP_STREAMS_HEAD TOP_STREAMS_TAIL;

std::vector<StreamInfo> parseTopStreams(const nlohmann::json& data) {
  auto streams = data.find("streams");
  if (streams == data.end() || !streams->is_object()) throw ApiError("streams missing");
  auto edges = streams->find("edges");
  if (edges == streams->end() || !edges->is_array()) throw ApiError("streams.edges missing");

  std::vector<StreamInfo> out;
  for (const auto& edge : *edges) {
    const nlohmann::json* node = objectOr(&edge, "node");
    if (!node) continue;
    const nlohmann::json* broadcaster = objectOr(node, "broadcaster");
    if (!broadcaster) continue;

    StreamInfo s;
    s.id = stringOr(node, "id");
    s.title = stringOr(node, "title");
    s.viewers = intOr(node, "viewersCount");
    s.previewUrl = stringOr(node, "previewImageURL");
    s.login = stringOr(broadcaster, "login");
    s.displayName = stringOr(broadcaster, "displayName");
    s.gameName = stringOr(objectOr(node, "game"), "name");
    out.push_back(std::move(s));
  }
  return out;
}

// Twitch quirk: streams(first: n) can come back a few edges short. Seen live on
// 2026-12-03 only with a language filter (27 to 29 for 30, 9 for 10); without
// one it gave exactly n every time that day (in 2026-10 it gave n-1). A
// category's list comes back short even without a filter (categoryStreams). Ask
// for five more than wanted, capped at 30 (the most Twitch accepts), and trim
// back to `first`.
std::vector<StreamInfo> topStreams(GqlClient& gql, int first, const std::string& language) {
  if (first <= 0) return {};
  const int want = first;
  const int ask = std::min(want, 25) + 5;  // never want + 5: that overflows near INT_MAX
  // A language goes in as an enum, never as a variable: Twitch rejects a
  // string there. With none it is kTopStreamsQuery.
  const std::string query = TOP_STREAMS_HEAD + browseLanguageOption(language) + TOP_STREAMS_TAIL;
  std::vector<StreamInfo> streams = parseTopStreams(gql.query(query, nlohmann::json{{"first", ask}}));
  if (streams.size() > static_cast<size_t>(want)) streams.resize(static_cast<size_t>(want));
  return streams;
}

}  // namespace twitch
