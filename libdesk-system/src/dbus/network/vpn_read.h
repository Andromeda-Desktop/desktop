#pragma once

#include "dbus/network/openvpn_config.h"
#include "dbus/network/vpn_setup.h"
#include "dbus/network/wireguard_config.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

// Makes a VPN draft out of whatever the user has: a file, pasted text or the text of a scanned code. It finds out
// itself which kind of VPN it is.
namespace vpn_read {

  struct Problem {
    enum class Kind : std::uint8_t {
      Unreadable, // The file cannot be opened, or is too large to be a VPN.
      NotAVpn,
      Wireguard,    // `wireguard` says what is wrong.
      OpenVpn,      // `openvpn` says what is wrong.
      NoPlugin,     // OpenVPN support is not installed.
      Refused,      // NetworkManager's importer cannot use the file.
      ImportFailed, // The importer itself failed.
    };
    Kind kind = Kind::NotAVpn;
    wireguard_config::Problem wireguard;
    openvpn_config::Problem openvpn;
  };

  using Done = std::function<void(std::expected<VpnDraft, Problem>)>;

  // `done` runs once: at once for WireGuard and for a problem in the text, later on the main loop for OpenVPN.
  // `fileName` gives the draft its name (empty for pasted text: the server's name does). `directory` is where the
  // files that an OpenVPN file names are; one outside it or a hidden one is not read, and with it empty none is.
  void fromText(std::string_view text, const std::string& fileName, const std::filesystem::path& directory, Done done);
  // Reads on a worker thread.
  void fromFile(const std::filesystem::path& path, Done done);

  [[nodiscard]] VpnDraft fromWireguard(wireguard_config::Config config, const std::string& fileName);

  // Removes what reading left on disk for a draft that is not saved in the end.
  void discard(const VpnDraft& draft);

  // "work-vpn.conf" gives "work-vpn".
  [[nodiscard]] std::string nameFrom(const std::string& fileName, const std::vector<std::string>& servers);

} // namespace vpn_read
