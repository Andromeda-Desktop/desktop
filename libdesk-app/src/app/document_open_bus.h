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
    // Must arrange a real compositor check; this bool only says the request
    // was queued, not that playback started or that placement succeeded.
    std::function<bool(const std::vector<std::string>&, const std::string&)> guardedOpen;
  };

  [[nodiscard]] std::optional<Offer> findPlayer(SessionBus& bus);
  // A false result after a guarded attempt must not be retried as ordinary Open.
  [[nodiscard]] bool send(
      SessionBus& bus, const Offer& offer, const std::vector<std::string>& uris, const std::string& activationToken
  );
  // Registered on the primary Player object only when wired to a compositor capability.
  void serve(sdbus::IObject& object, SessionBus& bus, Callbacks& callbacks);
} // namespace document_open_bus
