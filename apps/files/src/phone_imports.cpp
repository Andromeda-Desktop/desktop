#include "phone_imports.h"

#include "state_file.h"

#include <algorithm>
#include <fstream>
#include <glib.h>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace phone_imports {
  namespace {
    fs::path stateFile() { return fs::path(g_get_user_state_dir()) / "andromeda" / "files" / "phone-imports.json"; }

    nlohmann::json read() {
      std::ifstream in(stateFile());
      auto doc = nlohmann::json::parse(in, nullptr, false);
      return doc.is_object() ? std::move(doc) : nlohmann::json::object();
    }
  } // namespace

  Log load(const std::string& deviceId) {
    Log log;
    const nlohmann::json doc = read();
    if (const auto it = doc.find("dest:" + deviceId); it != doc.end() && it->is_string()) {
      log.destination = it->get<std::string>();
    }
    if (const auto it = doc.find(deviceId); it != doc.end() && it->is_array()) {
      for (const auto& path : *it) {
        if (path.is_string()) {
          log.photos.insert(path.get<std::string>());
        }
      }
    }
    return log;
  }

  void remember(const std::string& deviceId, const std::string& photo) {
    nlohmann::json doc = read();
    nlohmann::json& photos = doc[deviceId];
    if (!photos.is_array()) {
      photos = nlohmann::json::array();
    }
    if (std::ranges::find(photos, nlohmann::json(photo)) == photos.end()) {
      photos.push_back(photo);
      writeStateJson(stateFile(), doc);
    }
  }

  void setDestination(const std::string& deviceId, const fs::path& folder) {
    nlohmann::json doc = read();
    doc["dest:" + deviceId] = folder.string();
    writeStateJson(stateFile(), doc);
  }
} // namespace phone_imports
