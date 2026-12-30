#include "phone_imports.h"

#include "state_file.h"

#include <algorithm>
#include <glib.h>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace phone_imports {
  namespace {
    fs::path stateFile() { return fs::path(g_get_user_state_dir()) / "andromeda" / "files" / "phone-imports.json"; }

    nlohmann::json read() {
      const auto text = readStateFile(stateFile());
      auto doc = text ? nlohmann::json::parse(*text, nullptr, false) : nlohmann::json();
      return doc.is_object() ? std::move(doc) : nlohmann::json::object();
    }

    // A phone's id names its list of photos, "dest:<id>" its folder.
    bool whole(const nlohmann::json& doc) {
      if (!doc.is_object()) {
        return false;
      }
      return std::ranges::all_of(doc.items(), [](const auto& entry) {
        std::vector<std::string> photos;
        return entry.key().starts_with("dest:") ? entry.value().is_string() : takeStrings(entry.value(), photos);
      });
    }

    void save(const nlohmann::json& doc) { saveStateJson(stateFile(), doc, -1, whole); }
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
      save(doc);
    }
  }

  void setDestination(const std::string& deviceId, const fs::path& folder) {
    nlohmann::json doc = read();
    doc["dest:" + deviceId] = folder.string();
    save(doc);
  }
} // namespace phone_imports
