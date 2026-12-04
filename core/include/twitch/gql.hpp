#pragma once
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "twitch/http.hpp"

namespace twitch {

// Twitch's own web client ID. Works anonymously for public data.
inline constexpr const char* kWebClientId = "kimne78kx3ncx6brgo4mv6wki5h1ko";
inline constexpr const char* kGqlUrl = "https://gql.twitch.tv/gql";

class GqlClient {
 public:
  explicit GqlClient(HttpClient& http, std::string clientId = kWebClientId);

  // Runs one GraphQL query and returns its "data" object.
  // Throws ApiError on non-200, invalid JSON, a non-empty "errors" array, or missing "data".
  nlohmann::json query(const std::string& query,
                       const nlohmann::json& variables = nlohmann::json::object());

  // Like query(), but lets through errors that only hit fields the caller can do without.
  // Twitch answers a field it couldn't fill with that field set to null and an error whose
  // "path" names it (["user", "followers"]). optionalFields lists such fields by the keys they
  // have in data, dotted: "user.followers" also covers anything under it
  // ("user.followers.totalCount"). An error is let through only when its path starts with one
  // of them and every object above that field is still in data, so a null that spread past
  // the field (a non-null child taking its parent with it) still throws. Any other error, an
  // error without a path, or errors with no data object throw ApiError as query() does. The
  // caller's parser must read every listed field as optional.
  nlohmann::json queryWithOptionalFields(const std::string& query, const nlohmann::json& variables,
                                         const std::vector<std::string>& optionalFields);

 private:
  nlohmann::json run(const std::string& query, const nlohmann::json& variables,
                     const std::vector<std::string>& optionalFields);

  HttpClient& http_;
  std::string clientId_;
};

}  // namespace twitch
