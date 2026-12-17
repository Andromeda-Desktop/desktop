#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

class SessionBus;
namespace sdbus { class IObject; }

namespace document_open_bus {

  // Deliberately not a general GIO launch proxy. The caller may request an
  // offer only after GIO selected the native Player desktop entry.
  inline constexpr auto kFiles = "dev.andromeda.Files";
  inline constexpr auto kPlayer = "dev.andromeda.Player";
  inline constexpr auto kPath = "/dev/andromeda/Player";
  inline constexpr auto kInterface = "dev.andromeda.DocumentOpen1";

  struct Offer {
    std::string owner; // bus-issued unique name, never a well-known destination
    std::string registration; // opaque compositor registration of the receiving Wayland connection
  };
  struct Callbacks {
    std::function<std::string()> registration;
    // Reply once, after real placement and successful handoff, or on refusal.
    std::function<void(const std::vector<std::string>&, const std::string&, std::function<void(bool)>)> guardedOpen;
  };

  enum class Probe { AbsentOrLegacy, Ineligible, Ready };
  struct Lookup {
    Probe probe = Probe::Ineligible;
    std::optional<Offer> offer;
  };
  [[nodiscard]] Lookup findPlayer(SessionBus& bus);
  // A false result after a guarded attempt must not be retried as ordinary Open.
  [[nodiscard]] bool send(
      SessionBus& bus, const Offer& offer, const std::vector<std::string>& uris, const std::string& activationToken,
      std::function<void(bool)> terminal
  );
  // Registered on the primary Player object only when wired to a compositor capability.
  void serve(sdbus::IObject& object, SessionBus& bus, Callbacks& callbacks);
} // namespace document_open_bus
