#include "twitch/gql.hpp"

#include "twitch/error.hpp"

namespace twitch {
namespace {

std::string errorMessage(const nlohmann::json& error) {
  if (error.is_object()) {
    auto it = error.find("message");
    if (it != error.end() && it->is_string()) return it->get<std::string>();
  }
  return "unknown error";
}

// "user.stream.game" -> {"user", "stream", "game"}.
std::vector<std::string> splitPath(const std::string& dotted) {
  std::vector<std::string> names;
  size_t start = 0;
  while (start <= dotted.size()) {
    size_t dot = dotted.find('.', start);
    if (dot == std::string::npos) dot = dotted.size();
    names.push_back(dotted.substr(start, dot - start));
    start = dot + 1;
  }
  return names;
}

// True when `error` only hit one of the optional fields: its path starts with that field's
// names, and everything above the field is still in data (the null stopped at the field and
// did not spread to its parents).
bool hitsOnlyOptional(const nlohmann::json& error, const nlohmann::json& data,
                      const std::vector<std::string>& optionalFields) {
  if (!error.is_object()) return false;
  auto pathIt = error.find("path");
  if (pathIt == error.end() || !pathIt->is_array()) return false;
  const nlohmann::json& path = *pathIt;

  for (const std::string& field : optionalFields) {
    const std::vector<std::string> names = splitPath(field);
    if (names.empty() || path.size() < names.size()) continue;
    bool matches = true;
    for (size_t i = 0; i < names.size() && matches; ++i)
      matches = path[i].is_string() && path[i].get_ref<const std::string&>() == names[i];
    if (!matches) continue;

    const nlohmann::json* at = &data;
    bool parentsThere = true;
    for (size_t i = 0; i + 1 < names.size() && parentsThere; ++i) {
      auto next = at->find(names[i]);
      parentsThere = next != at->end() && next->is_object();
      if (parentsThere) at = &*next;
    }
    if (parentsThere) return true;
  }
  return false;
}

}  // namespace

GqlClient::GqlClient(HttpClient& http, std::string clientId)
    : http_(http), clientId_(std::move(clientId)) {}

nlohmann::json GqlClient::query(const std::string& query, const nlohmann::json& variables) {
  return run(query, variables, {});
}

nlohmann::json GqlClient::queryWithOptionalFields(const std::string& query,
                                                  const nlohmann::json& variables,
                                                  const std::vector<std::string>& optionalFields) {
  return run(query, variables, optionalFields);
}

nlohmann::json GqlClient::run(const std::string& query, const nlohmann::json& variables,
                              const std::vector<std::string>& optionalFields) {
  HttpRequest req;
  req.method = "POST";
  req.url = kGqlUrl;
  req.headers = {{"Client-Id", clientId_}, {"Content-Type", "application/json"}};
  // error_handler_t::replace: invalid UTF-8 in any query/variables can never throw here.
  req.body = nlohmann::json{{"query", query}, {"variables", variables}}.dump(
      -1, ' ', false, nlohmann::json::error_handler_t::replace);

  HttpResponse res = http_.send(req);
  if (res.status != 200) throw HttpStatusError("GQL HTTP " + std::to_string(res.status), res.status);

  nlohmann::json body = nlohmann::json::parse(res.body, nullptr, /*allow_exceptions=*/false);
  if (body.is_discarded()) throw ApiError("GQL response is not JSON");

  if (!body.is_object()) throw ApiError("GQL response has no data");

  auto data = body.find("data");
  const bool haveData = data != body.end() && data->is_object();

  auto errors = body.find("errors");
  if (errors != body.end() && errors->is_array() && !errors->empty()) {
    // Without optional fields (or without data) the first error fails the request.
    // Otherwise only an error that hit something other than an optional field does.
    if (optionalFields.empty() || !haveData) throw ApiError("GQL error: " + errorMessage((*errors)[0]));
    for (const auto& error : *errors)
      if (!hitsOnlyOptional(error, *data, optionalFields))
        throw ApiError("GQL error: " + errorMessage(error));
  }

  if (data == body.end() || data->is_null()) throw ApiError("GQL response has no data");
  return *data;
}

}  // namespace twitch
