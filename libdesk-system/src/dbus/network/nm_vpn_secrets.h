#pragma once

#include "dbus/network/nm_profile.h"

#include <cstdint>
#include <string>
#include <vector>

// What a NetworkManager GetSecrets call for a VPN asks for, and the reply that carries the typed values.
namespace nm_vpn_secrets {

  inline constexpr auto kVpnSetting = "vpn";
  inline constexpr auto kWireguardSetting = "wireguard";

  enum class FieldKind : std::uint8_t {
    Password,
    Code, // A one-time code the server asks for.
    KeyPassword,
    ProxyPassword,
    PrivateKey,
    PresharedKey,
    Other,
  };

  struct Field {
    FieldKind kind = FieldKind::Password;
    std::string key;      // The secret's name in the setting.
    std::string peer;     // PresharedKey: the peer's public key.
    bool visible = false; // The typed text may show: a code that the server allows to show.

    bool operator==(const Field&) const = default;
  };

  struct Ask {
    std::vector<Field> fields;
    // What the server wrote beside its request for a code, cut to one short paragraph; empty otherwise.
    std::string message;
    // The server refused the password it got; NetworkManager asks for another one.
    bool again = false;
    // The last field is a code that goes to the server inside the password (OpenVPN's static challenge).
    bool codeInPassword = false;

    bool operator==(const Ask&) const = default;
  };

  // `connection` and `hints` as GetSecrets passes them for `settingName` (kVpnSetting or kWireguardSetting). Hints name
  // the missing secrets; without them the VPN's own data says what its sign-in needs.
  [[nodiscard]] Ask
  askFor(const nm_profile::Settings& connection, const std::string& settingName, const std::vector<std::string>& hints);

  // `values` in the order of `ask.fields`.
  [[nodiscard]] nm_profile::Settings
  reply(const std::string& settingName, const Ask& ask, const std::vector<std::string>& values);

} // namespace nm_vpn_secrets
