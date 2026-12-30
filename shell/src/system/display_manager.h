#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The system login screen: which display managers are installed, which one display-manager.service points at, and
// the polkit switch (systemctl enable -f) between them. The change applies at the next start.
class SystemBus;

namespace display_manager {

  struct Entry {
    std::string unit; // "greetd.service"
    std::string name; // "Andromeda", "GDM"
  };

  inline constexpr const char* kAndromedaUnit = "greetd.service";

  // greetd counts only with the Andromeda greeter's config; others when their unit file exists and they would start.
  // The active one is always among them, so there is a way back.
  [[nodiscard]] std::vector<Entry> installed();
  // Unit display-manager.service links to; empty without one.
  [[nodiscard]] std::string activeUnit();
  [[nodiscard]] std::string nameOf(const std::string& unit);
  // Debian's sddm.service and others start only when /etc/X11/default-display-manager names them: enabled without that,
  // the computer comes up with no login screen. `unitText` is the unit file, `defaultFile` the text of that file.
  [[nodiscard]] bool wouldStart(std::string_view unit, std::string_view unitText, std::string_view defaultFile);
  // The Andromeda greeter is installed and another login screen starts the desktop.
  [[nodiscard]] bool andromedaStandsBy();
  // EnableUnitFiles(unit, force) through the shell's polkit agent. `denied`: polkit refused or the user cancelled. A
  // failed switch leaves the login screen that was active.
  void switchTo(
      SystemBus* bus, const std::string& unit, std::function<void(bool ok, bool denied, std::string error)> reply
  );

} // namespace display_manager
