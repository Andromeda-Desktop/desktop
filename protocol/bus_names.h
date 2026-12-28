#pragma once

// D-Bus names every binary shares (C13): the compositor, andromeda-services, the shell and apps compile this header.
namespace busname {

  // The system daemon (system/crates/andromeda-system).
  inline constexpr const char* kSystem1 = "org.andromeda.System1";
  // The bus daemon itself: NameHasOwner, NameOwnerChanged, ListNames.
  inline constexpr const char* kDaemon = "org.freedesktop.DBus";
  inline constexpr const char* kDaemonPath = "/org/freedesktop/DBus";
  // The xdg-desktop-portal frontend: the caller our portal impl objects accept.
  inline constexpr const char* kPortalFrontend = "org.freedesktop.portal.Desktop";
  // The shell (shell/src/dbus/andromeda/shell_service.cpp). Our ScreenCast portal casts the source it names.
  inline constexpr const char* kShell = "org.andromeda.Shell1";

} // namespace busname
