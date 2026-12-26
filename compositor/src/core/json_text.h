#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace andromeda {

  // `json` as text. Window titles, app ids and file names come from apps and files, so they need not be UTF-8; plain
  // dump() throws on such a string and would end the session. Here U+FFFD stands for each wrong byte.
  [[nodiscard]] inline std::string jsonText(const nlohmann::json& json, int indent = -1) {
    return json.dump(indent, ' ', false, nlohmann::json::error_handler_t::replace);
  }

} // namespace andromeda
