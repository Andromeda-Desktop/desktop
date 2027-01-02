#pragma once

#include <cstdint>
#include <string_view>

// What a permission word of the store's service ("files:home:ro", "talk:org.freedesktop.secrets", …) reaches.
namespace store_reach {

  enum class Kind : std::uint8_t {
    Full,
    Snap,
    Android, // asks when it needs something
    Outside, // past the app's sandbox altogether
    AllFiles,
    HomeFiles,
    Folder,
    Session, // the whole session bus
    Passwords,
    Keys,
    Devices,
    Microphone,
    Bluetooth,
    Usb,
    GameInput,
    Internet,
    People,
    Settings,
    OtherApps, // also every word that is not known here
    Windows,   // X11
    System,
    Machines,
    Printers,
  };

  // Named: a folder with no purpose of its own, called by `Reach::name`.
  enum class Folder : std::uint8_t {
    Named,
    Documents,
    Downloads,
    Music,
    Pictures,
    Videos,
    Desktop,
    Public,
    Templates,
    Drives,
    Network,
    System,
  };

  // The views point into the permission word.
  struct Reach {
    Kind kind = Kind::OtherApps;
    std::string_view word; // without ":ro"
    bool readOnly = false;
    Folder folder = Folder::Named; // of Kind::Folder
    std::string_view name;
  };

  [[nodiscard]] Reach classify(std::string_view permission);

} // namespace store_reach
