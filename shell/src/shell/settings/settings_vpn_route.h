#pragma once

#include "shell/settings/settings_picture.h"

#include <cstdint>
#include <memory>
#include <string>

class Label;

namespace settings {

  // The way out of this computer: what goes through the VPN in the accent colour, what goes past it in grey.
  struct VpnRoute {
    enum class Lane : std::uint8_t {
      Both, // Through the VPN and past it.
      Server, // Only the way to and through the VPN, as far as `reached` says.
    };
    // Lane::Server: how far the check came, and whether it stopped there.
    enum class Reached : std::uint8_t { Computer, Server, End };

    Lane lane = Lane::Both;
    Reached reached = Reached::End;
    bool broken = false;
    std::string name; // The VPN's
    bool everything = true;
    Label** nameLabel = nullptr; // For a name that is still being typed.
  };

  [[nodiscard]] std::unique_ptr<Flex> makeVpnRoute(const VpnRoute& route, float scale);

} // namespace settings
