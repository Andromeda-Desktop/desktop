#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace sdbus {
  class IConnection;
  class IProxy;
}

// The one owner of D-Bus caller identity (AR8): handlers ask here who sent the message being processed.

// Who sent a bus message. A Flatpak app is known by its app id. Any other process of this process's user is the host,
// which can already act as that user.
struct BusCaller {
  enum class Kind : std::uint8_t { Host, Sandboxed };
  Kind kind = Kind::Host;
  std::string appId; // Sandboxed only: [Application] name from the app's /.flatpak-info.
  std::string instanceId; // Sandboxed only: [Instance] instance-id, one per running sandbox; empty when absent.
  bool network = true; // false only for a Flatpak app that has no network access
  std::uint32_t pid = 0; // a Flatpak app's bus pid is its bus proxy's; join on instanceId instead

  bool operator==(const BusCaller&) const = default;
};

// The identity of unique name `sender`; nullopt when the bus gives no pidfd, the caller runs as another user, the
// process root cannot be read, or the process exits during the lookup. Blocks for one bus round trip.
[[nodiscard]] std::optional<BusCaller> busCaller(sdbus::IConnection& bus, std::string_view sender);

// The program file of unique name `sender`, a process of this user, as the kernel knows it (/proc/<pid>/exe), also after
// an update replaced the file. Empty where busCaller gives nothing, and for a sandboxed app, whose paths are its own.
// Hygiene, not a boundary: a process of the same user can still take over the program itself. Blocks for two bus round
// trips.
[[nodiscard]] std::string callerProgram(sdbus::IConnection& bus, std::string_view sender);

// The identity of process `pid` (a Wayland client's, from the compositor); nullopt when its root cannot be read.
[[nodiscard]] std::optional<BusCaller> processCaller(std::uint32_t pid);

// The process behind bus peer `name`, to find an application by the pid the compositor names; it identifies no caller
// (busCaller does). `daemon` is the bus daemon's object on that bus and owns the pending reply. Throws sdbus::Error
// when the question cannot be sent.
void findPeerPid(sdbus::IProxy& daemon, const std::string& name, std::function<void(std::optional<std::uint32_t>)> done);

// True when `sender` (a unique name) owns `name` now. Blocks for one bus round trip; zero uses the bus timeout.
[[nodiscard]] bool isNameOwner(
    sdbus::IConnection& bus, std::string_view name, std::string_view sender, std::uint64_t timeoutUs = 0
);

// Throws org.freedesktop.DBus.Error.AccessDenied unless the message `bus` is processing comes from the owner of
// `name`: a daemon that calls back into our agent objects (NetworkManager, iwd).
void requireNameOwner(sdbus::IConnection& bus, std::string_view name);

// requireNameOwner for the xdg-desktop-portal frontend. Every org.freedesktop.impl.portal.* method calls it first,
// except: high-rate session methods (Notify*, Clipboard) check the session owner, which only the frontend can be;
// Settings Read/ReadAll serve public values to apps that run without a frontend; ScreenCast also serves our shell, and
// Close serves whoever created the session or request.
void requirePortalFrontend(sdbus::IConnection& bus);
// Same check as requirePortalFrontend; returns the verified request sender generation.
[[nodiscard]] std::string requirePortalFrontendOwner(sdbus::IConnection& bus);
