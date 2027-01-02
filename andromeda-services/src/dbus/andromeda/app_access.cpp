#include "dbus/andromeda/app_access.h"

#include "dbus/andromeda/store_reach.h"
#include "i18n/i18n.h"

#include <algorithm>
#include <string_view>
#include <utility>

namespace {

  std::string tr(std::string_view key) { return i18n::tr("desk.app-access." + std::string(key)); }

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

namespace app_access {

  std::vector<Access> list(const std::vector<std::string>& permissions) {
    Access full{.glyph = "lock-open", .label = tr("full"), .wide = true, .fixed = true};
    Access snap{.glyph = "shield", .label = tr("snap"), .fixed = true};
    Access android{.glyph = "shield-check", .label = tr("android"), .fixed = true};
    Access outside{.glyph = "apps", .label = tr("outside"), .wide = true};
    Access everything{.glyph = "folder", .label = tr("files-all"), .wide = true};
    Access home{.glyph = "folder", .label = tr("files-home"), .wide = true};
    Access session{.glyph = "apps", .label = tr("apps"), .wide = true};
    Access passwords{.glyph = "lock", .label = tr("passwords"), .wide = true};
    Access keys{.glyph = "key", .label = tr("keys"), .wide = true};
    Access folders{.glyph = "folder"};
    Access microphone{.glyph = "microphone", .label = tr("microphone")};
    Access devices{.glyph = "camera", .label = tr("devices")};
    Access input{.glyph = "device-gamepad", .label = tr("input")};
    Access usb{.glyph = "device-usb", .label = tr("usb")};
    Access machines{.glyph = "cpu", .label = tr("machines")};
    Access bluetooth{.glyph = "bluetooth", .label = tr("bluetooth")};
    Access internet{.glyph = "world", .label = tr("internet")};
    Access people{.glyph = "users", .label = tr("people")};
    Access settings{.glyph = "settings", .label = tr("other-settings")};
    Access others{.glyph = "apps", .label = tr("some-apps")};
    Access screen{.glyph = "keyboard", .label = tr("windows")};
    Access computer{.glyph = "cpu", .label = tr("system")};
    Access printers{.glyph = "printer", .label = tr("printers")};

    std::vector<std::string> names;
    const auto row = [&](const store_reach::Reach& reach) -> Access& {
      using store_reach::Kind;
      switch (reach.kind) {
      case Kind::Full:
        return full;
      case Kind::Snap:
        return snap;
      case Kind::Android:
        return android;
      case Kind::Outside:
        return outside;
      case Kind::AllFiles:
        everything.label = tr(reach.readOnly ? "files-all-read" : "files-all");
        return everything;
      case Kind::HomeFiles:
        home.label = tr(reach.readOnly ? "files-home-read" : "files-home");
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
    for (Access* each : {&full, &snap, &android, &outside, &everything, &home, &session, &passwords, &keys, &folders, &devices, &microphone, &bluetooth,
                         &usb, &input, &internet, &people, &settings, &others, &screen, &computer, &machines, &printers}) {
      if (!each->words.empty()) {
        rows.push_back(std::move(*each));
      }
    }
    return rows;
  }

  std::string line(const std::vector<std::string>& permissions) {
    const auto rows = list(permissions);
    if (rows.size() < 2) {
      return rows.empty() ? std::string() : rows.front().label;
    }
    return i18n::tr("desk.app-access.and-more", "first", rows.front().label, "count", rows.size() - 1);
  }

  std::string all(const std::vector<std::string>& permissions) {
    std::string labels;
    for (const Access& row : list(permissions)) {
      labels += (labels.empty() ? "" : "; ") + row.label;
    }
    return labels;
  }

} // namespace app_access
