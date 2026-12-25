#pragma once

#include "dbus/network/openvpn_config.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Turns an OpenVPN file into NetworkManager's settings with NetworkManager's own importer: libnm and the OpenVPN
// plugin, loaded in a helper process (`andromeda-shell vpn-import <dir>`), so a hostile file or a faulty plugin
// cannot take the shell with it and the shell links no libnm.
namespace openvpn_import {

  struct Route {
    std::string address;
    std::uint32_t prefix = 0;
    std::string nextHop; // Empty: the VPN's own.
    std::int64_t metric = -1;

    bool operator==(const Route&) const = default;
  };

  struct Profile {
    // The "vpn" setting's data and secrets, as the plugin names them.
    std::map<std::string, std::string> data;
    std::map<std::string, std::string> secrets;
    std::vector<Route> routes4;
    std::vector<Route> routes6;

    bool operator==(const Profile&) const = default;
  };

  enum class Error : std::uint8_t {
    NoPlugin, // NetworkManager's OpenVPN plugin is not installed.
    Refused,  // The importer cannot use the file.
    Failed,   // The helper did not start, crashed or took too long.
  };

  // $XDG_DATA_HOME/andromeda/vpn; empty when no data home is known. Each VPN keeps its certificates in a directory of
  // its own there, named like its profile, so removing the VPN removes them.
  [[nodiscard]] std::filesystem::path storeDirectory();
  // The directory of the profile `uuid`; empty when that is no uuid.
  [[nodiscard]] std::filesystem::path storedDirectory(std::string_view uuid);
  // Deletes it.
  void removeStored(std::string_view uuid);

  using Done = std::function<void(std::expected<Profile, Error>)>;
  // `done` runs once, on the main loop. On an error the directory of `uuid` is gone again.
  void start(const openvpn_config::Config& config, const std::string& uuid, Done done);

  // The helper's main: imports <dir>/import.ovpn and prints the profile as JSON.
  [[nodiscard]] int helperMain(const std::filesystem::path& directory);
  [[nodiscard]] std::expected<Profile, Error> parseHelperOutput(std::string_view json);

} // namespace openvpn_import
