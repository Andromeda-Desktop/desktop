#pragma once

#include "dbus/network/network_types.h"
#include "protocols/async_file_writer.h"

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
  // Written off the loop, and `read` gives the new notes at once; `done` runs on the loop when they are on the disk.
  // False when `uuid` names no profile; `done(false)` has run then.
  bool write(std::string_view uuid, const Notes& notes, andromeda::WriteDone done = {});

} // namespace vpn_notes
