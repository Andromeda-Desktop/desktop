#include "dbus/network/hotspot_clients.h"

#include "core/log.h"

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <linux/neighbour.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <map>
#include <net/if.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace hotspot_clients {

  namespace {

    constexpr Logger kLog("hotspot");

    constexpr std::uint16_t kReachableStates = NUD_REACHABLE | NUD_STALE | NUD_DELAY | NUD_PROBE;
    constexpr auto kLeasesDirectory = "/var/lib/NetworkManager/dnsmasq-";
    constexpr timeval kDumpTimeout{.tv_sec = 1, .tv_usec = 0};

    std::string formatMac(const std::uint8_t* bytes) {
      constexpr char kDigits[] = "0123456789abcdef";
      std::string mac;
      for (int i = 0; i < 6; ++i) {
        if (i != 0) {
          mac += ':';
        }
        mac += kDigits[bytes[i] >> 4];
        mac += kDigits[bytes[i] & 0x0F];
      }
      return mac;
    }

    // A MAC as six colon-separated hex pairs, lowercased; nullopt for any other text.
    std::optional<std::string> normalizeMac(std::string_view text) {
      if (text.size() != 17) {
        return std::nullopt;
      }
      std::string mac(text);
      for (std::size_t i = 0; i < mac.size(); ++i) {
        const auto c = static_cast<unsigned char>(mac[i]);
        if (i % 3 == 2) {
          if (c != ':') {
            return std::nullopt;
          }
        } else if (std::isxdigit(c) == 0) {
          return std::nullopt;
        } else {
          mac[i] = static_cast<char>(std::tolower(c));
        }
      }
      return mac;
    }

    bool isIpv4(const std::string& text) {
      in_addr address{};
      return ::inet_pton(AF_INET, text.c_str(), &address) == 1;
    }

    bool isNumber(std::string_view text) {
      if (text.empty()) {
        return false;
      }
      for (const char c : text) {
        if (std::isdigit(static_cast<unsigned char>(c)) == 0) {
          return false;
        }
      }
      return true;
    }

    bool isPrintable(std::string_view text) {
      for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7F) {
          return false;
        }
      }
      return true;
    }

    template <typename T>
    bool load(std::span<const std::uint8_t> bytes, std::size_t offset, T& out) {
      if (offset > bytes.size() || bytes.size() - offset < sizeof(T)) {
        return false;
      }
      std::memcpy(&out, bytes.data() + offset, sizeof(T));
      return true;
    }

  } // namespace

  std::vector<Lease> parseLeases(std::string_view text) {
    std::vector<Lease> leases;
    std::istringstream lines{std::string(text)};
    std::string line;
    while (std::getline(lines, line)) {
      std::istringstream fields(line);
      std::string expiry;
      std::string mac;
      std::string ip;
      std::string name;
      if (!(fields >> expiry >> mac >> ip >> name) || !isNumber(expiry)) {
        continue;
      }
      const auto normalized = normalizeMac(mac);
      if (!normalized.has_value() || !isIpv4(ip) || !isPrintable(name)) {
        continue;
      }
      leases.push_back(Lease{.mac = *normalized, .ip = std::move(ip), .name = name == "*" ? std::string() : name});
    }
    return leases;
  }

  bool parseNeighbourBatch(std::span<const std::uint8_t> bytes, std::uint32_t ifindex, std::vector<Neighbour>& out) {
    std::size_t offset = 0;
    nlmsghdr header{};
    while (load(bytes, offset, header)) {
      if (header.nlmsg_len < sizeof(nlmsghdr) || header.nlmsg_len > bytes.size() - offset) {
        return true;
      }
      if (header.nlmsg_type == NLMSG_DONE || header.nlmsg_type == NLMSG_ERROR) {
        return true;
      }
      const std::size_t end = offset + header.nlmsg_len;
      ndmsg neighbour{};
      if (header.nlmsg_type == RTM_NEWNEIGH && load(bytes, offset + NLMSG_HDRLEN, neighbour)
          && neighbour.ndm_family == AF_INET && static_cast<std::uint32_t>(neighbour.ndm_ifindex) == ifindex
          && (neighbour.ndm_state & kReachableStates) != 0) {
        std::optional<std::string> mac;
        std::optional<std::string> ip;
        std::size_t attributeOffset = offset + NLMSG_HDRLEN + NLMSG_ALIGN(sizeof(ndmsg));
        rtattr attribute{};
        while (attributeOffset + sizeof(rtattr) <= end && load(bytes, attributeOffset, attribute)
               && attribute.rta_len >= sizeof(rtattr) && attributeOffset + attribute.rta_len <= end) {
          const std::size_t payload = attribute.rta_len - sizeof(rtattr);
          const std::uint8_t* data = bytes.data() + attributeOffset + RTA_LENGTH(0);
          if (attribute.rta_type == NDA_LLADDR && payload == 6) {
            mac = formatMac(data);
          } else if (attribute.rta_type == NDA_DST && payload == sizeof(in_addr)) {
            char text[INET_ADDRSTRLEN] = {};
            if (::inet_ntop(AF_INET, data, text, sizeof(text)) != nullptr) {
              ip = text;
            }
          }
          attributeOffset += RTA_ALIGN(attribute.rta_len);
        }
        if (mac.has_value() && ip.has_value()) {
          out.push_back(Neighbour{.mac = std::move(*mac), .ip = std::move(*ip)});
        }
      }
      offset += NLMSG_ALIGN(header.nlmsg_len);
    }
    return false;
  }

  std::vector<Client> join(std::vector<Neighbour> neighbours, const std::vector<Lease>& leases) {
    std::map<std::string, Client> byMac;
    for (Neighbour& neighbour : neighbours) {
      byMac.try_emplace(neighbour.mac, Client{.mac = neighbour.mac, .ip = std::move(neighbour.ip), .name = {}});
    }
    for (const Lease& lease : leases) {
      const auto client = byMac.find(lease.mac);
      if (client != byMac.end() && !lease.name.empty()) {
        client->second.name = lease.name;
      }
    }
    std::vector<Client> clients;
    clients.reserve(byMac.size());
    for (auto& [mac, client] : byMac) {
      clients.push_back(std::move(client));
    }
    return clients;
  }

  namespace {

    std::vector<Neighbour> readNeighbours(std::uint32_t ifindex) {
      std::vector<Neighbour> neighbours;
      const int fd = ::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
      if (fd < 0) {
        kLog.warn("neighbour table: netlink socket failed: {}", std::strerror(errno));
        return neighbours;
      }
      // The kernel then lists only this interface; the batch parser filters it again for kernels without the option.
      constexpr int kOn = 1;
      (void)::setsockopt(fd, SOL_NETLINK, NETLINK_GET_STRICT_CHK, &kOn, sizeof(kOn));
      (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &kDumpTimeout, sizeof(kDumpTimeout));
      struct {
        nlmsghdr header;
        ndmsg message;
      } request{};
      request.header.nlmsg_len = sizeof(request);
      request.header.nlmsg_type = RTM_GETNEIGH;
      request.header.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
      request.header.nlmsg_seq = 1;
      request.message.ndm_family = AF_INET;
      request.message.ndm_ifindex = static_cast<std::int32_t>(ifindex);
      if (::send(fd, &request, sizeof(request), 0) != static_cast<ssize_t>(sizeof(request))) {
        kLog.warn("neighbour table: netlink request failed: {}", std::strerror(errno));
        ::close(fd);
        return neighbours;
      }
      std::vector<std::uint8_t> buffer(32768);
      for (;;) {
        const ssize_t received = ::recv(fd, buffer.data(), buffer.size(), 0);
        if (received <= 0) {
          break;
        }
        if (parseNeighbourBatch(std::span<const std::uint8_t>(buffer.data(), static_cast<std::size_t>(received)),
                                ifindex, neighbours)) {
          break;
        }
      }
      ::close(fd);
      return neighbours;
    }

    std::vector<Lease> readLeases(const std::string& interface) {
      std::ifstream file(kLeasesDirectory + interface + ".leases");
      if (!file) {
        return {};
      }
      std::ostringstream text;
      text << file.rdbuf();
      return parseLeases(text.str());
    }

  } // namespace

  std::vector<Client> read(const std::string& interface) {
    const std::uint32_t ifindex = ::if_nametoindex(interface.c_str());
    if (ifindex == 0) {
      return {};
    }
    return join(readNeighbours(ifindex), readLeases(interface));
  }

} // namespace hotspot_clients
