#include "system/display_manager.h"

#include "dbus/system_interactive_call.h"
#include "util/file_utils.h"

#include <algorithm>
#include <filesystem>
#include <systemd/sd-bus.h>
#include <utility>

namespace display_manager {

  namespace {

    constexpr auto kGreeterConfig = "/usr/share/andromeda-greeter/greetd.toml";
    // A greeter package from before the rename.
    constexpr auto kOldGreeterConfig = "/usr/share/noctalia-greeter/greetd.toml";
    constexpr auto kAlias = "/etc/systemd/system/display-manager.service";
    constexpr auto kDebianDefault = "/etc/X11/default-display-manager";
    // Unit and name. gdm3 is Debian's name for GDM.
    constexpr std::pair<std::string_view, std::string_view> kOthers[] = {
        {"gdm3.service", "GDM"},
        {"gdm.service", "GDM"},
        {"sddm.service", "SDDM"},
        {"plasmalogin.service", "Plasma Login Manager"},
        {"lightdm.service", "LightDM"},
        {"cosmic-greeter.service", "COSMIC Greeter"},
        {"ly.service", "Ly"},
        {"lxdm.service", "LXDM"},
    };

    std::filesystem::path unitPath(const std::string& unit) {
      std::error_code ec;
      for (const char* dir : {"/etc/systemd/system/", "/usr/lib/systemd/system/", "/lib/systemd/system/"}) {
        std::filesystem::path path = std::string(dir) + unit;
        if (std::filesystem::exists(path, ec)) {
          return path;
        }
      }
      return {};
    }

    // The unit's real file name: Ubuntu's gdm3.service is a link to gdm.service, which display-manager.service
    // then points at. Empty when the unit is not installed.
    std::string realUnit(const std::string& unit) {
      const std::filesystem::path path = unitPath(unit);
      if (path.empty()) {
        return {};
      }
      std::error_code ec;
      const auto real = std::filesystem::canonical(path, ec);
      return ec ? unit : real.filename().string();
    }

  } // namespace

  std::string nameOf(const std::string& unit) {
    if (unit == kAndromedaUnit) {
      return "Andromeda";
    }
    const auto* const known = std::ranges::find(kOthers, unit, [](const auto& other) { return other.first; });
    return known != std::end(kOthers) ? std::string(known->second) : unit.substr(0, unit.rfind('.'));
  }

  bool wouldStart(std::string_view unit, std::string_view unitText, std::string_view defaultFile) {
    if (!unitText.contains("default-display-manager")) {
      return true;
    }
    std::string_view program = defaultFile.substr(0, defaultFile.find('\n'));
    program.remove_prefix(program.rfind('/') + 1); // npos + 1 is 0
    return program == unit.substr(0, unit.rfind('.'));
  }

  std::vector<Entry> installed() {
    std::vector<Entry> out;
    std::error_code ec;
    if (std::filesystem::exists(kGreeterConfig, ec) || std::filesystem::exists(kOldGreeterConfig, ec)) {
      out.push_back({.unit = kAndromedaUnit, .name = nameOf(kAndromedaUnit)});
    }
    const std::string active = activeUnit();
    const std::string defaultFile = FileUtils::readSmallTextFile(kDebianDefault).value_or("");
    const auto add = [&](const std::string& unit) {
      if (!unit.empty() && std::ranges::find(out, unit, &Entry::unit) == out.end()) {
        out.push_back({.unit = unit, .name = nameOf(unit)});
      }
    };
    for (const auto& [unit, name] : kOthers) {
      const std::string real = realUnit(std::string(unit));
      if (real == active || wouldStart(real, FileUtils::readSmallTextFile(unitPath(real)).value_or(""), defaultFile)) {
        add(real);
      }
    }
    if (active != kAndromedaUnit) {
      add(active);
    }
    return out;
  }

  std::string activeUnit() {
    std::error_code ec;
    const auto target = std::filesystem::read_symlink(kAlias, ec);
    return ec ? std::string{} : target.filename().string();
  }

  bool andromedaStandsBy() {
    const auto screens = installed();
    return screens.size() >= 2 && screens.front().unit == kAndromedaUnit && activeUnit() != kAndromedaUnit;
  }

  void switchTo(
      SystemBus* bus, const std::string& unit, std::function<void(bool ok, bool denied, std::string error)> reply
  ) {
    if (bus == nullptr) {
      reply(false, false, "no system bus");
      return;
    }
    dbus::callInteractive(
        *bus,
        "org.freedesktop.systemd1", "/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager", "EnableUnitFiles",
        [&unit](sd_bus_message* m) { return sd_bus_message_append(m, "asbb", 1, unit.c_str(), 0, 1); },
        [reply = std::move(reply), unit](sd_bus_message* result, std::string error) {
          // systemd also answers well for a unit that it does not enable.
          if (result != nullptr && activeUnit() != unit) {
            reply(false, false, unit + " cannot be the login screen");
            return;
          }
          const bool denied = error.contains("AccessDenied") || error.contains("NotAuthorized")
                              || error.contains("Dismissed") || error.contains("InteractiveAuthorizationRequired");
          reply(result != nullptr, denied, std::move(error));
        }
    );
  }

} // namespace display_manager
