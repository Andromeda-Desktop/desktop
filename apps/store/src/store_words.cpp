#include "store_words.h"

#include "i18n/i18n.h"

#include <algorithm>
#include <array>
#include <utility>

namespace {

  std::string tr(std::string_view key) { return i18n::tr("store." + std::string(key)); }

  // The folders Flatpak names by their purpose, and a key for each.
  constexpr std::array kFolders{
      std::pair{"xdg-documents", "documents"}, std::pair{"xdg-download", "downloads"}, std::pair{"xdg-music", "music"},
      std::pair{"xdg-pictures", "pictures"},   std::pair{"xdg-videos", "videos"},      std::pair{"xdg-desktop", "desktop"},
      std::pair{"xdg-public-share", "public"}, std::pair{"xdg-templates", "templates"},
  };

  // "xdg-pictures", "xdg-music/Podcasts", "~/Games", "/mnt": a folder's name for people. Settings and caches of other
  // programs have none: they say nothing to anyone and make long lists.
  std::string folderName(std::string_view place) {
    for (const auto& [word, key] : kFolders) {
      if (place == word) {
        return tr("folder." + std::string(key));
      }
      if (place.starts_with(std::string(word) + "/")) {
        return std::string(place.substr(place.rfind('/') + 1));
      }
    }
    if (place.starts_with("~/.") || place.starts_with("xdg-") || place.starts_with("/run") || place.starts_with("/tmp") ||
        place.starts_with("/var") || place.starts_with("host-")) {
      return {};
    }
    return std::string(place);
  }

} // namespace

namespace store_words {

  std::vector<Access> access(const std::vector<std::string>& permissions) {
    Access everything{.glyph = "folder", .label = tr("access.files-all"), .wide = true};
    Access home{.glyph = "folder", .label = tr("access.files-home"), .wide = true};
    Access folders{.glyph = "folder"};
    Access settings{.glyph = "settings", .label = tr("access.other-settings")};
    Access internet{.glyph = "world", .label = tr("access.internet")};
    Access devices{.glyph = "camera", .label = tr("access.devices")};
    Access screen{.glyph = "keyboard", .label = tr("access.windows")};
    Access session{.glyph = "apps", .label = tr("access.apps"), .wide = true};
    Access computer{.glyph = "cpu", .label = tr("access.system")};
    Access outside{.glyph = "apps", .label = tr("access.outside"), .wide = true, .switchable = false};
    Access keys{.glyph = "key", .label = tr("access.keys")};
    Access printers{.glyph = "printer", .label = tr("access.printers")};
    for (const std::string& permission : permissions) {
      if (permission.starts_with("files:")) {
        const bool readOnly = permission.ends_with(":ro");
        const std::string word = readOnly ? permission.substr(0, permission.size() - 3) : permission;
        const std::string place = word.substr(6);
        if (place == "host") {
          everything.words.push_back(word);
          everything.label = tr(readOnly ? "access.files-all-read" : "access.files-all");
        } else if (place == "home" || place == "~") {
          home.words.push_back(word);
          home.label = tr(readOnly ? "access.files-home-read" : "access.files-home");
        } else if (const std::string name = folderName(place); !name.empty()) {
          folders.words.push_back(word);
          folders.label += (folders.label.empty() ? "" : ", ") + name;
        } else {
          settings.words.push_back(word);
        }
      } else if (permission == "network") {
        internet.words.push_back(permission);
      } else if (permission.starts_with("devices:")) {
        devices.words.push_back(permission);
      } else if (permission == "sockets:x11") {
        screen.words.push_back(permission);
      } else if (permission == "sockets:cups") {
        printers.words.push_back(permission);
      } else if (permission.starts_with("sockets:")) {
        keys.words.push_back(permission);
      } else if (permission == "bus:session") {
        session.words.push_back(permission);
      } else if (permission == "bus:system") {
        computer.words.push_back(permission);
      } else if (permission == "talk:org.freedesktop.Flatpak" || permission == "talk:org.freedesktop.systemd1") {
        outside.words.push_back(permission);
      }
    }
    std::vector<Access> rows;
    for (Access* row : {&outside, &everything, &home, &session, &folders, &settings, &internet, &devices, &screen, &computer,
                        &keys, &printers}) {
      if (!row->words.empty()) {
        rows.push_back(std::move(*row));
      }
    }
    return rows;
  }

  std::string accessLine(const std::vector<std::string>& permissions) {
    const auto rows = access(permissions);
    if (rows.size() < 2) {
      return rows.empty() ? std::string() : rows.front().label;
    }
    return i18n::tr("store.access.and-more", "first", rows.front().label, "count", rows.size() - 1);
  }

  std::string ago(std::int64_t then, std::int64_t now) {
    if (then <= 0 || then > now) {
      return {};
    }
    const long days = static_cast<long>((now - then) / 86'400);
    if (days == 0) {
      return tr("ago.today");
    }
    if (days < 14) {
      return i18n::trp("store.ago.days", days);
    }
    if (days < 60) {
      return i18n::trp("store.ago.weeks", days / 7);
    }
    return days < 730 ? i18n::trp("store.ago.months", days / 30) : i18n::trp("store.ago.years", days / 365);
  }

  std::optional<std::string> appOf(std::string_view address) {
    constexpr std::string_view kScheme = "appstream:";
    if (!address.starts_with(kScheme)) {
      return std::nullopt;
    }
    address.remove_prefix(kScheme.size());
    while (address.starts_with('/')) {
      address.remove_prefix(1);
    }
    address = address.substr(0, address.find_first_of("?#/"));
    if (address.ends_with(".desktop")) {
      address.remove_suffix(std::string_view(".desktop").size());
    }
    const auto plain = [](char c) {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    };
    if (address.empty() || address.size() > 255 || !std::ranges::all_of(address, plain)) {
      return std::nullopt;
    }
    return std::string(address);
  }

  std::string failure(std::string_view reason) {
    constexpr std::array kKnown{"network", "timeout", "space", "signature", "denied", "gone", "old"};
    return tr("failed." + std::string(std::ranges::contains(kKnown, reason) ? reason : std::string_view("other")));
  }

  bool openSource(std::string_view license) {
    return !license.empty() && !license.contains("LicenseRef-proprietary") && !license.contains("LicenseRef-Proprietary");
  }

} // namespace store_words
