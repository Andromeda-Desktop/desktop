#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The devices on a hotspot: the IPv4 neighbour table of its interface, named from NetworkManager's dnsmasq leases.
namespace hotspot_clients {

  struct Client {
    std::string mac; // aa:bb:cc:dd:ee:ff
    std::string ip;
    std::optional<std::string> name;

    bool operator==(const Client&) const = default;
  };

  struct Neighbour {
    std::string mac;
    std::string ip;
  };

  struct Lease {
    std::string mac;
    std::string ip;
    // Empty when the device gave no host name.
    std::string name;
  };

  // `<expiry> <mac> <ip> <host name or *> <client id or *>` per line. Lines that do not have this shape (IPv6
  // leases, truncated or damaged lines) are skipped.
  [[nodiscard]] std::vector<Lease> parseLeases(std::string_view text);

  // Appends the reachable IPv4 neighbours on interface index `ifindex` from one batch of an RTM_GETNEIGH dump.
  // Returns true when the batch ends the dump (NLMSG_DONE or an error message).
  bool parseNeighbourBatch(std::span<const std::uint8_t> bytes, std::uint32_t ifindex, std::vector<Neighbour>& out);

  // One client per MAC, ordered by MAC, named from the lease with that MAC.
  [[nodiscard]] std::vector<Client> join(std::vector<Neighbour> neighbours, const std::vector<Lease>& leases);

  // The clients now on `interface`: reads the kernel's neighbour table (netlink) and the interface's leases file
  // when it is readable. Empty when the interface is unknown.
  [[nodiscard]] std::vector<Client> read(const std::string& interface);

} // namespace hotspot_clients
