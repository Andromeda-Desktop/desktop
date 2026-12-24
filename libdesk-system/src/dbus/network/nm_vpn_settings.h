#pragma once

#include "dbus/network/nm_profile.h"
#include "dbus/network/vpn_setup.h"

#include <string>
#include <string_view>

// VPN drafts and details as NetworkManager connection settings, without a bus.
namespace nm_vpn_settings {

  // `login`: the user the profile is for, alone. `interfaceName`: WireGuard's, at most 15 characters.
  [[nodiscard]] nm_profile::Settings
  fromDraft(const VpnDraft& draft, const std::string& login, const std::string& interfaceName);

  // A free WireGuard interface name made from the VPN's name: the kernel takes 15 characters, a file name has more.
  [[nodiscard]] std::string interfaceName(std::string_view vpnName, const std::vector<std::string>& taken);

  // Nullopt when the settings are no VPN.
  [[nodiscard]] std::optional<VpnKind> kindOf(const nm_profile::Settings& settings);
  [[nodiscard]] std::optional<VpnDetails>
  details(const std::string& path, const nm_profile::Settings& settings, const std::string& login);

  // Writes `change` into settings read from NetworkManager. `secrets`: the profile's saved ones, needed when the
  // change writes a password (an update that brings one secret replaces them all).
  void apply(const VpnChange& change, nm_profile::Settings& settings, const nm_profile::Settings& secrets);

} // namespace nm_vpn_settings
