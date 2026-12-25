#include "store_words.h"

#include "dbus/andromeda/store_reach.h"
#include "i18n/i18n.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace {

  std::string tr(std::string_view key) { return i18n::tr("store." + std::string(key)); }

  std::string folderName(const store_reach::Reach& reach) {
    using store_reach::Folder;
    switch (reach.folder) {
    case Folder::Named:
      break;
    case Folder::Documents:
      return tr("folder.documents");
    case Folder::Downloads:
      return tr("folder.downloads");
    case Folder::Music:
      return tr("folder.music");
    case Folder::Pictures:
      return tr("folder.pictures");
    case Folder::Videos:
      return tr("folder.videos");
    case Folder::Desktop:
      return tr("folder.desktop");
    case Folder::Public:
      return tr("folder.public");
    case Folder::Templates:
      return tr("folder.templates");
    case Folder::Drives:
      return tr("folder.drives");
    case Folder::Network:
      return tr("folder.network");
    case Folder::System:
      return tr("folder.system");
    }
    return std::string(reach.name);
  }

} // namespace

namespace store_words {

  std::vector<Access> access(const std::vector<std::string>& permissions) {
    Access full{.glyph = "lock-open", .label = tr("access.full"), .wide = true, .fixed = true};
    Access snap{.glyph = "shield", .label = tr("access.snap"), .fixed = true};
    Access outside{.glyph = "apps", .label = tr("access.outside"), .wide = true};
    Access everything{.glyph = "folder", .label = tr("access.files-all"), .wide = true};
    Access home{.glyph = "folder", .label = tr("access.files-home"), .wide = true};
    Access session{.glyph = "apps", .label = tr("access.apps"), .wide = true};
    Access passwords{.glyph = "lock", .label = tr("access.passwords"), .wide = true};
    Access keys{.glyph = "key", .label = tr("access.keys"), .wide = true};
    Access folders{.glyph = "folder"};
    Access microphone{.glyph = "microphone", .label = tr("access.microphone")};
    Access devices{.glyph = "camera", .label = tr("access.devices")};
    Access input{.glyph = "device-gamepad", .label = tr("access.input")};
    Access usb{.glyph = "device-usb", .label = tr("access.usb")};
    Access machines{.glyph = "cpu", .label = tr("access.machines")};
    Access bluetooth{.glyph = "bluetooth", .label = tr("access.bluetooth")};
    Access internet{.glyph = "world", .label = tr("access.internet")};
    Access people{.glyph = "users", .label = tr("access.people")};
    Access settings{.glyph = "settings", .label = tr("access.other-settings")};
    Access others{.glyph = "apps", .label = tr("access.some-apps")};
    Access screen{.glyph = "keyboard", .label = tr("access.windows")};
    Access computer{.glyph = "cpu", .label = tr("access.system")};
    Access printers{.glyph = "printer", .label = tr("access.printers")};

    std::vector<std::string> names;
    const auto row = [&](const store_reach::Reach& reach) -> Access& {
      using store_reach::Kind;
      switch (reach.kind) {
      case Kind::Full:
        return full;
      case Kind::Snap:
        return snap;
      case Kind::Outside:
        return outside;
      case Kind::AllFiles:
        everything.label = tr(reach.readOnly ? "access.files-all-read" : "access.files-all");
        return everything;
      case Kind::HomeFiles:
        home.label = tr(reach.readOnly ? "access.files-home-read" : "access.files-home");
        return home;
      case Kind::Folder:
        if (const std::string name = folderName(reach); !std::ranges::contains(names, name)) {
          folders.label += (names.empty() ? "" : ", ") + name;
          names.push_back(name);
        }
        return folders;
      case Kind::Session:
        return session;
      case Kind::Passwords:
        return passwords;
      case Kind::Keys:
        return keys;
      case Kind::Devices:
        return devices;
      case Kind::Microphone:
        return microphone;
      case Kind::Bluetooth:
        return bluetooth;
      case Kind::Usb:
        return usb;
      case Kind::GameInput:
        return input;
      case Kind::Internet:
        return internet;
      case Kind::People:
        return people;
      case Kind::Settings:
        return settings;
      case Kind::OtherApps:
        break;
      case Kind::Windows:
        return screen;
      case Kind::System:
        return computer;
      case Kind::Machines:
        return machines;
      case Kind::Printers:
        return printers;
      }
      return others;
    };
    for (const std::string& permission : permissions) {
      const store_reach::Reach reach = store_reach::classify(permission);
      row(reach).words.emplace_back(reach.word);
    }
    std::vector<Access> rows;
    for (Access* each : {&full, &snap, &outside, &everything, &home, &session, &passwords, &keys, &folders, &devices, &microphone, &bluetooth,
                         &usb, &input, &internet, &people, &settings, &others, &screen, &computer, &machines, &printers}) {
      if (!each->words.empty()) {
        rows.push_back(std::move(*each));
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

  std::string count(std::uint64_t number) {
    if (number >= 995'000) {
      // "1.1 million", and from ten on without the tenth.
      const std::uint64_t tenths = (number + 50'000) / 100'000;
      const std::string whole = std::to_string(tenths / 10);
      return i18n::tr("store.million", "number", tenths < 100 && tenths % 10 != 0 ? whole + "." + std::to_string(tenths % 10) : whole);
    }
    if (number < 1'000) {
      return std::to_string(number);
    }
    // Two digits say enough.
    const std::uint64_t step = number < 10'000 ? 100 : number < 100'000 ? 1'000 : 10'000;
    std::string text = std::to_string((number + step / 2) / step * step);
    return text.insert(text.size() - 3, ",");
  }

  std::string rating(double mean) {
    const auto tenths = static_cast<int>(std::lround(mean * 10.0));
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
  }

  std::string goes(std::int64_t until, std::int64_t now) {
    const long hours = static_cast<long>((until - now) / 3600);
    return hours < 1 ? tr("try.soon") : i18n::trp("store.try.hours", hours);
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
    const auto plain = [](char c) {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    };
    if (address.empty() || address.size() > 255 || !std::ranges::all_of(address, plain)) {
      return std::nullopt;
    }
    return std::string(address);
  }

  std::string appOfUnit(std::string_view name) {
    constexpr std::string_view kFlatpak = "app-flatpak-";
    if (!name.starts_with(kFlatpak) || !name.ends_with(".scope")) {
      return std::string(name);
    }
    name.remove_prefix(kFlatpak.size());
    name = name.substr(0, name.rfind('-'));
    // systemd writes a "-" of the id as "\\x2d".
    std::string id(name);
    for (std::size_t at = id.find("\\x2d"); at != std::string::npos; at = id.find("\\x2d", at)) {
      id.replace(at++, 4, "-");
    }
    return id;
  }

  std::string appList(const std::string& about, const std::vector<std::pair<std::string, std::string>>& apps) {
    std::string text = "# " + about + "\n";
    for (const auto& [id, name] : apps) {
      text += id + "  " + name + "\n";
    }
    return text;
  }

  std::vector<std::pair<std::string, std::string>> readAppList(std::string_view text) {
    std::vector<std::pair<std::string, std::string>> apps;
    while (!text.empty()) {
      std::string_view line = text.substr(0, text.find('\n'));
      text.remove_prefix(std::min(line.size() + 1, text.size()));
      if (line.ends_with('\r')) {
        line.remove_suffix(1);
      }
      const std::string_view first = line.substr(0, line.find_first_of(" \t"));
      const auto id = appOf("appstream:" + std::string(first));
      // An id has a dot at least: "org.kde.krita". Everything else is a remark or another file.
      if (!id || *id != first || !id->contains('.') ||
          std::ranges::any_of(apps, [&](const auto& app) { return app.first == *id; })) {
        continue;
      }
      const std::size_t name = line.find_first_not_of(" \t", first.size());
      apps.emplace_back(*id, name != std::string_view::npos ? std::string(line.substr(name)) : *id);
    }
    return apps;
  }

  std::string failure(std::string_view reason, std::string_view source) {
    constexpr std::array kKnown{"network", "timeout", "space",        "signature", "denied", "gone",
                                "old",     "busy",    "update-first", "conflict",  "needed", "permissions"};
    // These sentences name Flathub.
    constexpr std::array kFlathub{"network", "timeout", "signature", "gone"};
    const bool elsewhere = !source.empty() && source != "flathub" && std::ranges::contains(kFlathub, reason);
    const std::string key(std::ranges::contains(kKnown, reason) ? reason : std::string_view("other"));
    return tr((elsewhere ? "failed.elsewhere-" : "failed.") + key);
  }

  std::string stayed(std::string_view reason, std::string_view source) { return tr("stayed") + " " + failure(reason, source); }

  bool openSource(std::string_view license) {
    return !license.empty() && !license.contains("LicenseRef-proprietary") && !license.contains("LicenseRef-Proprietary");
  }

} // namespace store_words
