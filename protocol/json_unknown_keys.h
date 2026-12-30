#pragma once

#include <initializer_list>
#include <nlohmann/json.hpp>
#include <string>

namespace andromeda {

  // An entry may hold keys of a newer version: unknownKeys() keeps them, as JSON, and withKeys() puts them back.
  [[nodiscard]] inline std::string unknownKeys(const nlohmann::json& entry, std::initializer_list<const char*> known) {
    nlohmann::json rest = entry;
    for (const char* key : known) {
      rest.erase(key);
    }
    return rest.empty() ? std::string() : rest.dump();
  }

  [[nodiscard]] inline nlohmann::json withKeys(const std::string& unknown, nlohmann::json entry) {
    if (unknown.empty()) {
      return entry;
    }
    auto all = nlohmann::json::parse(unknown);
    all.update(entry);
    return all;
  }

} // namespace andromeda
