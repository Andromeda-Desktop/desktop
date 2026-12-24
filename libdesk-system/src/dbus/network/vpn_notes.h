#pragma once

#include "dbus/network/network_types.h"

#include <optional>
#include <string>
#include <string_view>

// What Andromeda knows of a saved VPN beyond NetworkManager's profile, in a small file beside its certificates
// (openvpn_import::storeDirectory), named by the profile's uuid. The profile itself has a place for such data, but on
// Ubuntu, where NetworkManager keeps profiles as netplan files, it comes back empty. openvpn_import::removeStored
// removes the notes too. Main thread only.
namespace vpn_notes {

  // The question of a static challenge: a code that is typed beside the password at each connect.
  struct Code {
    std::string question;
    bool visible = false;

    bool operator==(const Code&) const = default;
  };

  struct Notes {
    std::optional<Code> code;
    VpnTurnOn turnOn = VpnTurnOn::Never;

    bool operator==(const Notes&) const = default;
  };

  // Empty notes when there are none.
  [[nodiscard]] Notes read(std::string_view uuid);
  bool write(std::string_view uuid, const Notes& notes);

} // namespace vpn_notes
