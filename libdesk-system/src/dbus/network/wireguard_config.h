#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// A WireGuard configuration as wg-quick(8) reads it: from a file, pasted text or a scanned code.
namespace wireguard_config {

  struct Cidr {
    std::string address; // As inet_ntop writes it.
    std::uint32_t prefix = 0;
    bool v6 = false;

    [[nodiscard]] std::string text() const { return address + "/" + std::to_string(prefix); }
    bool operator==(const Cidr&) const = default;
  };

  struct Peer {
    std::string publicKey;
    std::string presharedKey; // Empty: none.
    std::string endpoint;     // host:port or [v6]:port; empty: this peer only answers.
    std::vector<Cidr> allowedIps;
    std::uint16_t keepalive = 0; // Seconds; 0: off.

    bool operator==(const Peer&) const = default;
  };

  struct Config {
    std::string privateKey;
    std::vector<Cidr> addresses;
    std::vector<std::string> dns; // IP addresses.
    std::vector<std::string> dnsSearch;
    std::uint16_t listenPort = 0;
    std::uint32_t mtu = 0;
    std::uint32_t fwmark = 0;
    std::vector<Peer> peers;
    // The file has PreUp, PostUp, PreDown or PostDown. They would run as root, so nothing here reads them.
    bool commandsLeftOut = false;

    // Everything on this computer goes through the VPN: its peers take every IPv4 address. IPv6 that they do not
    // take must not go around it then (nm_vpn_settings blocks it).
    [[nodiscard]] bool takesEverything() const;
    bool operator==(const Config&) const = default;
  };

  enum class ProblemKind : std::uint8_t {
    NotWireguard,
    TooLong,
    Amnezia,     // Made for AmneziaWG, which plain WireGuard cannot talk to.
    UnknownLine, // A line that WireGuard does not know, or that is not "name = value".
    BadKey,      // Not a WireGuard key: 44 characters.
    BadAddress,
    BadServer, // Endpoint is not host:port.
    BadNumber,
    NoPrivateKey,
    NoAddress,
    NoPeer,
    NoPublicKey,
    NoServer, // No peer has an address to connect to.
  };

  struct Problem {
    ProblemKind kind = ProblemKind::NotWireguard;
    int line = 0; // From 1; 0: the file as a whole.
    // The setting's name as WireGuard writes it ("Endpoint"); never its value, which can be a key.
    std::string field;

    bool operator==(const Problem&) const = default;
  };

  // The ranges ("0.0.0.0/0") take every address of IPv4 or IPv6, whole or as two halves.
  [[nodiscard]] bool takeAll(const std::vector<std::string>& ranges, bool v6);

  [[nodiscard]] bool looksLikeWireguard(std::string_view text);
  [[nodiscard]] std::expected<Config, Problem> parse(std::string_view text);

  // 32 bytes in base64.
  [[nodiscard]] bool isKey(std::string_view text);
  // Splits host:port, [v6]:port; nullopt when either half is not usable.
  struct HostPort {
    std::string host;
    std::uint16_t port = 0;
  };
  [[nodiscard]] std::optional<HostPort> splitEndpoint(std::string_view endpoint);

} // namespace wireguard_config
