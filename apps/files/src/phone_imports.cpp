#include "phone_imports.h"

#include "state_file.h"

#include <algorithm>
#include <glib.h>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace phone_imports {
  namespace {
    fs::path stateFile() { return fs::path(g_get_user_state_dir()) / "andromeda" / "files" / "phone-imports.json"; }

    // A phone's id names its list of photos, "dest:<id>" its folder; another "<name>:<id>" is a newer version's.
    bool understood(const std::string& key, const nlohmann::json& value) {
      if (key.starts_with("dest:")) {
        return value.is_string();
      }
      return key.contains(':') || value.is_array();
    }

    nlohmann::json read() {
      const auto text = readStateFile(stateFile());
      auto doc = text ? nlohmann::json::parse(*text, nullptr, false) : nlohmann::json();
      if (!doc.is_object()) {
        return nlohmann::json::object();
      }
      // A bad entry is in the copy that the first save keeps, and in no later file.
      for (auto it = doc.begin(); it != doc.end();) {
        it = understood(it.key(), it.value()) ? std::next(it) : doc.erase(it);
      }
      return doc;
    }

    bool whole(const nlohmann::json& doc) {
      return doc.is_object() && std::ranges::all_of(doc.items(), [](const auto& entry) {
        return understood(entry.key(), entry.value());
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
      if (photos.size() > kMostImported) {
        photos.erase(photos.begin(), photos.end() - static_cast<std::ptrdiff_t>(kMostImported));
      }
      save(doc);
    }
  }

  void setDestination(const std::string& deviceId, const fs::path& folder) {
    nlohmann::json doc = read();
    doc["dest:" + deviceId] = folder.string();
    save(doc);
  }
} // namespace phone_imports
