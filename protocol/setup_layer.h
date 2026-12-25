#pragma once

// The setup in use (docs/setup-file.md §4): one file per owner in the current setup folder, between the user's
// hand-written files and the settings file the owner writes itself. Written by andromeda-setup:
//   drop = [["layout", "gap"], …]   paths of the replaced parts, ignored in the hand-written files
//   [settings]                      laid over what is left

#include "protocols/toml.h"
#include "protocols/xdg_dirs.h"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace setup_layer {

  using Path = std::vector<std::string>;

  // The setup folder that an offline `config export` or `config validate` tries before it is in use; else empty.
  [[nodiscard]] inline std::filesystem::path trialDir() { return xdg::detail::fromEnv("ANDROMEDA_SETUP_DIR"); }

  // The text a file the owner writes itself gets with the setup on trial, as `<root>/<path>` in settings-scopes.toml
  // ("config/settings.toml"). Empty without a trial.
  [[nodiscard]] inline std::filesystem::path trialFile(std::string_view entry) {
    const std::filesystem::path trial = trialDir();
    return trial.empty() ? trial : trial / "new" / entry;
  }

  // Empty without a home.
  [[nodiscard]] inline std::filesystem::path file(std::string_view owner) {
    std::filesystem::path dir;
    if (std::filesystem::path trial = trialDir(); !trial.empty()) {
      dir = std::move(trial);
    } else if (const std::string state = xdg::stateHome(); !state.empty()) {
      dir = std::filesystem::path(state) / "andromeda/setups/current";
    } else {
      return {};
    }
    return dir / (std::string(owner) + ".toml");
  }

  [[nodiscard]] inline bool exists(const std::filesystem::path& file) {
    std::error_code error;
    return !file.empty() && std::filesystem::exists(file, error);
  }

  [[nodiscard]] inline std::vector<Path> droppedPaths(const toml::table& layer) {
    std::vector<Path> paths;
    if (const toml::array* drop = layer["drop"].as_array()) {
      for (const toml::node& entry : *drop) {
        Path path;
        if (const toml::array* segments = entry.as_array()) {
          for (const toml::node& segment : *segments) {
            path.push_back(segment.value_or(std::string()));
          }
        }
        if (!path.empty()) {
          paths.push_back(std::move(path));
        }
      }
    }
    return paths;
  }

  // Removes `path` and every table that leaves empty: an empty table can read as a value that is set.
  inline void drop(toml::table& base, const Path& path) {
    std::vector<toml::table*> chain{&base};
    for (std::size_t depth = 0; depth + 1 < path.size(); ++depth) {
      toml::table* next = chain.back()->get_as<toml::table>(path[depth]);
      if (next == nullptr) {
        return;
      }
      chain.push_back(next);
    }
    if (chain.back()->erase(path.back()) == 0) {
      return;
    }
    for (std::size_t depth = chain.size() - 1; depth > 0 && chain[depth]->empty(); --depth) {
      chain[depth - 1]->erase(path[depth - 1]);
    }
  }

} // namespace setup_layer
