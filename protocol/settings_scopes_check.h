#pragma once

// For an app's settings test: every key the app writes has a part in an exported setup (settings-scopes.toml).

#define TOML_HEADER_ONLY 1
#define TOML_EXCEPTIONS 0
#include "protocols/toml.h"

#include <set>
#include <string>
#include <string_view>

namespace settings_scopes {

  inline void collectKeys(const toml::table& table, const std::string& prefix, std::set<std::string>& keys) {
    for (const auto& [key, node] : table) {
      const std::string path = prefix + std::string(key.str());
      if (const toml::table* child = node.as_table()) {
        collectKeys(*child, path + ".", keys);
      } else {
        keys.insert(path);
      }
    }
  }

  // One line per problem: a key of `written` (the app's default settings) that [app.<app>] does not list, or a listed
  // key the app does not write. A path with a <name> stands for every key of its table, which may be empty.
  inline std::string problems(const std::string& scopesFile, std::string_view app, std::string_view written) {
    const toml::parse_result scopes = toml::parse_file(scopesFile);
    const toml::parse_result settings = toml::parse(written);
    if (!scopes || !settings) {
      return "the scopes file or the settings do not parse\n";
    }
    std::set<std::string> keys;
    collectKeys(settings.table(), "", keys);
    const toml::table* parts = scopes.table()["app"][app].as_table();
    if (parts == nullptr) {
      return "[app." + std::string(app) + "] is missing\n";
    }
    std::string out;
    for (const auto& [part, paths] : *parts) {
      if (part.str() != "app" && part.str() != "command" && part.str() != "never") {
        out += std::string(part.str()) + " is not a part\n";
      }
      for (const toml::node& node : *paths.as_array()) {
        const std::string path = node.value_or(std::string{});
        if (const auto name = path.find('<'); name != std::string::npos) {
          std::erase_if(keys, [&](const std::string& key) { return key.starts_with(path.substr(0, name)); });
        } else if (keys.erase(path) == 0) {
          out += path + " is listed but is no setting\n";
        }
      }
    }
    for (const std::string& key : keys) {
      out += key + " has no part: add it to protocol/settings-scopes.toml\n";
    }
    return out;
  }

} // namespace settings_scopes
