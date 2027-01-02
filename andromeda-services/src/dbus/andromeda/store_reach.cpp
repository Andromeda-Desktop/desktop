#include "dbus/andromeda/store_reach.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <utility>

namespace store_reach {
  namespace {

    // The folders Flatpak names by their purpose.
    constexpr std::array kFolders{
        std::pair{"xdg-documents", Folder::Documents}, std::pair{"xdg-download", Folder::Downloads},
        std::pair{"xdg-music", Folder::Music},         std::pair{"xdg-pictures", Folder::Pictures},
        std::pair{"xdg-videos", Folder::Videos},       std::pair{"xdg-desktop", Folder::Desktop},
        std::pair{"xdg-public-share", Folder::Public}, std::pair{"xdg-templates", Folder::Templates},
    };

    // `place` is `of` or lies in it.
    bool in(std::string_view place, std::string_view of) {
      return place.starts_with(of) && (place.size() == of.size() || place[of.size()] == '/');
    }

    bool inAny(std::string_view place, std::initializer_list<std::string_view> of) {
      return std::ranges::any_of(of, [place](std::string_view folder) { return in(place, folder); });
    }

    // `word` allows the service `name` of a bus, by its name or by a pattern like "org.freedesktop.*".
    bool covers(std::string_view word, std::string_view name) {
      return word == name || (word.ends_with(".*") && name.starts_with(word.substr(0, word.size() - 1)));
    }

    // `word` names a service of the family `of` ("org.kde.kwalletd6" of "org.kde.kwalletd"), or allows them all.
    bool reaches(std::string_view word, std::initializer_list<std::string_view> of) {
      return std::ranges::any_of(of, [word](std::string_view name) {
        return word.starts_with(name) || covers(word, name);
      });
    }

    // Settings and caches of other programs are no folder to people: they say nothing to anyone and make long lists.
    void folder(Reach& reach, std::string_view place) {
      reach.kind = Kind::Folder;
      for (const auto& [word, purpose] : kFolders) {
        if (place == word) {
          reach.folder = purpose;
          return;
        }
        if (in(place, word)) {
          reach.name = place.substr(place.rfind('/') + 1);
          break;
        }
      }
      if (reach.name.empty()) {
        if (inAny(place, {"/media", "/run/media", "/mnt"})) {
          reach.folder = Folder::Drives;
          return;
        }
        if (in(place, "xdg-run/gvfs") || in(place, "xdg-run/gvfsd")) {
          reach.folder = Folder::Network;
          return;
        }
        if (inAny(place, {"host-os", "host-etc", "host-root", "/etc", "/usr", "/opt", "/var", "/run", "/tmp", "/sys",
                          "/proc", "/dev"})) {
          reach.folder = Folder::System;
          return;
        }
        if (!place.starts_with("~/.") && !place.starts_with("home/.") && !place.starts_with("xdg-")) {
          reach.name = place.starts_with("home/") ? place.substr(5) : place;
        }
      }
      if (reach.name.empty()) {
        reach.kind = in(place, "xdg-run") && !in(place, "xdg-run/dconf") ? Kind::OtherApps : Kind::Settings;
      }
    }

    void files(Reach& reach, std::string_view place) {
      if (place == "host") {
        reach.kind = Kind::AllFiles;
      } else if (place == "home" || place == "~") {
        reach.kind = Kind::HomeFiles;
      } else if (in(place, "xdg-run/pipewire-0") || in(place, "xdg-run/pulse")) {
        // PipeWire itself records what it plays, and every microphone.
        reach.kind = Kind::Microphone;
      } else if (inAny(place, {"xdg-run/keyring", "xdg-data/keyrings", "~/.local/share/keyrings"})) {
        reach.kind = Kind::Passwords;
      } else if (inAny(place, {"~/.ssh", "~/.gnupg", "xdg-run/gnupg", "xdg-run/gcr"})) {
        reach.kind = Kind::Keys;
      } else if (
          // Who writes here decides what runs outside: containers, services, and what the sandbox itself allows.
          inAny(place, {"xdg-run/docker.sock", "xdg-run/podman", "/run/docker.sock", "/var/run/docker.sock",
                        "xdg-run/systemd"})
          || (!reach.readOnly
              && (inAny(place, {"xdg-data/flatpak", "~/.local/share/flatpak", "xdg-config/autostart",
                                "~/.config/autostart", "xdg-config/systemd", "~/.config/systemd", "~/.bashrc",
                                "~/.profile", "~/.zshrc"})
                  || place == "xdg-data" || place == "xdg-config" || place == "~/.local" || place == "~/.config"
                  || place == "~/.local/share"))
      ) {
        reach.kind = Kind::Outside;
      } else {
        folder(reach, place);
      }
    }

    void service(Reach& reach, std::string_view name) {
      if (reaches(name, {"org.freedesktop.Flatpak", "org.freedesktop.systemd1", "org.freedesktop.impl.portal",
                         "org.andromeda."})) {
        reach.kind = Kind::Outside;
      } else if (reaches(name, {"org.freedesktop.secrets", "org.kde.kwalletd", "org.gnome.keyring"})) {
        reach.kind = Kind::Passwords;
      } else if (reaches(
                     name, {"org.gnome.evolution.dataserver", "org.gnome.OnlineAccounts", "org.freedesktop.Akonadi"}
                 )) {
        reach.kind = Kind::People;
      } else if (reaches(name, {"ca.desrt.dconf"})) {
        reach.kind = Kind::Settings;
      } else if (reaches(name, {"org.gtk.vfs"})) {
        reach.kind = Kind::Folder;
        reach.folder = Folder::Network;
      }
    }

  } // namespace

  Reach classify(std::string_view permission) {
    Reach reach;
    reach.readOnly = permission.ends_with(":ro");
    reach.word = reach.readOnly ? permission.substr(0, permission.size() - 3) : permission;
    const std::size_t colon = reach.word.find(':');
    const std::string_view kind = reach.word.substr(0, colon);
    const std::string_view rest = colon != std::string_view::npos ? reach.word.substr(colon + 1) : std::string_view();
    if (kind == "files") {
      files(reach, rest);
    } else if (kind == "full") {
      reach.kind = Kind::Full;
    } else if (kind == "snap") {
      reach.kind = Kind::Snap;
    } else if (kind == "android") {
      reach.kind = Kind::Android;
    } else if (kind == "network") {
      reach.kind = Kind::Internet;
    } else if (kind == "devices") {
      reach.kind = rest == "input" ? Kind::GameInput
          : rest == "usb"          ? Kind::Usb
          : rest == "kvm"          ? Kind::Machines
          : rest == "shm"          ? Kind::OtherApps
                                   : Kind::Devices;
    } else if (kind == "sockets") {
      reach.kind = rest == "pulseaudio" ? Kind::Microphone
          : rest == "x11"               ? Kind::Windows
          : rest == "cups"              ? Kind::Printers
                                        : Kind::Keys;
    } else if (kind == "features") {
      reach.kind = Kind::Bluetooth;
    } else if (kind == "bus") {
      reach.kind = rest == "session" ? Kind::Session : Kind::System;
    } else if (kind == "system") {
      reach.kind = reaches(rest, {"org.bluez"}) ? Kind::Bluetooth : Kind::System;
    } else if (kind == "talk") {
      service(reach, rest);
    }
    return reach;
  }

} // namespace store_reach
