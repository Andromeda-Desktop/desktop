#include "store_words.h"

#include "i18n/i18n.h"

#include <algorithm>
#include <cmath>
#include <array>
#include <initializer_list>
#include <utility>

namespace {

  std::string tr(std::string_view key) { return i18n::tr("store." + std::string(key)); }

  // The folders Flatpak names by their purpose, and a key for each.
  constexpr std::array kFolders{
      std::pair{"xdg-documents", "documents"}, std::pair{"xdg-download", "downloads"}, std::pair{"xdg-music", "music"},
      std::pair{"xdg-pictures", "pictures"},   std::pair{"xdg-videos", "videos"},      std::pair{"xdg-desktop", "desktop"},
      std::pair{"xdg-public-share", "public"}, std::pair{"xdg-templates", "templates"},
  };

  // `place` is `of` or lies in it.
  bool in(std::string_view place, std::string_view of) {
    return place.starts_with(of) && (place.size() == of.size() || place[of.size()] == '/');
  }

  bool inAny(std::string_view place, std::initializer_list<std::string_view> of) {
    return std::ranges::any_of(of, [place](std::string_view folder) { return in(place, folder); });
  }

  // "xdg-pictures", "xdg-music/Podcasts", "~/Games", "/mnt": a folder's name for people. Settings and caches of other
  // programs have none: they say nothing to anyone and make long lists.
  std::string folderName(std::string_view place) {
    for (const auto& [word, key] : kFolders) {
      if (place == word) {
        return tr("folder." + std::string(key));
      }
      if (in(place, word)) {
        return std::string(place.substr(place.rfind('/') + 1));
      }
    }
    if (inAny(place, {"/media", "/run/media", "/mnt"})) {
      return tr("folder.drives");
    }
    if (in(place, "xdg-run/gvfs") || in(place, "xdg-run/gvfsd")) {
      return tr("folder.network");
    }
    if (inAny(place, {"host-os", "host-etc", "host-root", "/etc", "/usr", "/opt", "/var", "/run", "/tmp", "/sys", "/proc", "/dev"})) {
      return tr("folder.system");
    }
    if (place.starts_with("~/.") || place.starts_with("home/.") || place.starts_with("xdg-")) {
      return {};
    }
    return std::string(place.starts_with("home/") ? place.substr(5) : place);
  }

  // `word` allows the service `name` of a bus, by its name or by a pattern like "org.freedesktop.*".
  bool covers(std::string_view word, std::string_view name) {
    return word == name || (word.ends_with(".*") && name.starts_with(word.substr(0, word.size() - 1)));
  }

  // `word` names a service of the family `of` ("org.kde.kwalletd6" of "org.kde.kwalletd"), or allows them all.
  bool reaches(std::string_view word, std::initializer_list<std::string_view> of) {
    return std::ranges::any_of(of, [word](std::string_view name) { return word.starts_with(name) || covers(word, name); });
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
    const auto folder = [&](const std::string& name) -> Access& {
      if (!std::ranges::contains(names, name)) {
        folders.label += (names.empty() ? "" : ", ") + name;
        names.push_back(name);
      }
      return folders;
    };
    const auto files = [&](std::string_view place, bool readOnly) -> Access& {
      if (place == "host") {
        everything.label = tr(readOnly ? "access.files-all-read" : "access.files-all");
        return everything;
      }
      if (place == "home" || place == "~") {
        home.label = tr(readOnly ? "access.files-home-read" : "access.files-home");
        return home;
      }
      // PipeWire itself records what it plays, and every microphone.
      if (in(place, "xdg-run/pipewire-0") || in(place, "xdg-run/pulse")) {
        return microphone;
      }
      if (inAny(place, {"xdg-run/keyring", "xdg-data/keyrings", "~/.local/share/keyrings"})) {
        return passwords;
      }
      if (inAny(place, {"~/.ssh", "~/.gnupg", "xdg-run/gnupg", "xdg-run/gcr"})) {
        return keys;
      }
      // Who writes here decides what runs outside: containers, services, and what the sandbox itself allows.
      if (inAny(place, {"xdg-run/docker.sock", "xdg-run/podman", "/run/docker.sock", "/var/run/docker.sock", "xdg-run/systemd"}) ||
          (!readOnly && inAny(place, {"xdg-data/flatpak", "~/.local/share/flatpak", "xdg-config/autostart", "~/.config/autostart",
                                      "xdg-config/systemd", "~/.config/systemd", "~/.bashrc", "~/.profile", "~/.zshrc"})) ||
          (!readOnly && (place == "xdg-data" || place == "xdg-config" || place == "~/.local" || place == "~/.config" ||
                         place == "~/.local/share"))) {
        return outside;
      }
      if (const std::string name = folderName(place); !name.empty()) {
        return folder(name);
      }
      return in(place, "xdg-run") && !in(place, "xdg-run/dconf") ? others : settings;
    };
    const auto device = [&](std::string_view name) -> Access& {
      return name == "input" ? input : name == "usb" ? usb : name == "kvm" ? machines : name == "shm" ? others : devices;
    };
    const auto socket = [&](std::string_view name) -> Access& {
      return name == "pulseaudio" ? microphone : name == "x11" ? screen : name == "cups" ? printers : keys;
    };
    const auto service = [&](std::string_view name) -> Access& {
      return reaches(name, {"org.freedesktop.Flatpak", "org.freedesktop.systemd1", "org.freedesktop.impl.portal", "org.andromeda."})
          ? outside
          : reaches(name, {"org.freedesktop.secrets", "org.kde.kwalletd", "org.gnome.keyring"}) ? passwords
          : reaches(name, {"org.gnome.evolution.dataserver", "org.gnome.OnlineAccounts", "org.freedesktop.Akonadi"}) ? people
          : reaches(name, {"ca.desrt.dconf"}) ? settings
          : reaches(name, {"org.gtk.vfs"}) ? folder(tr("folder.network"))
                                           : others;
    };
    for (const std::string& permission : permissions) {
      const bool readOnly = permission.ends_with(":ro");
      const std::string word = readOnly ? permission.substr(0, permission.size() - 3) : permission;
      const std::size_t colon = word.find(':');
      const std::string_view kind = std::string_view(word).substr(0, colon);
      const std::string_view rest = colon != std::string::npos ? std::string_view(word).substr(colon + 1) : std::string_view();
      Access& row = kind == "files"   ? files(rest, readOnly)
          : kind == "full"            ? full
          : kind == "snap"            ? snap
          : kind == "network"         ? internet
          : kind == "devices"         ? device(rest)
          : kind == "sockets"         ? socket(rest)
          : kind == "features"        ? bluetooth
          : kind == "bus"             ? (rest == "session" ? session : computer)
          : kind == "system"          ? (reaches(rest, {"org.bluez"}) ? bluetooth : computer)
          : kind == "talk"            ? service(rest)
                                      : others; // a word this window does not know yet still shows
      row.words.push_back(word);
    }
    std::vector<Access> rows;
    for (Access* row : {&full, &snap, &outside, &everything, &home, &session, &passwords, &keys, &folders, &devices, &microphone, &bluetooth,
                        &usb, &input, &internet, &people, &settings, &others, &screen, &computer, &machines, &printers}) {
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
                                "old",     "busy",    "update-first", "conflict",  "needed"};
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
