#pragma once

#include <nlohmann/json.hpp>

#include <string>

// `json` as text, for a document that holds text of apps, files or the clipboard. That text need not be UTF-8, and
// plain dump() throws on such a string. Here U+FFFD stands for each wrong byte.
[[nodiscard]] inline std::string jsonText(const nlohmann::json& json, int indent = -1) {
  return json.dump(indent, ' ', false, nlohmann::json::error_handler_t::replace);
}
