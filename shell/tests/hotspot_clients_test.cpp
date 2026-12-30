#include "dbus/network/hotspot_clients.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <arpa/inet.h>
#include <array>
#include <cstring>
#include <linux/neighbour.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <optional>
#include <string>
#include <sys/socket.h>
#include <vector>

namespace {

  using hotspot_clients::Client;
  using hotspot_clients::Lease;
  using hotspot_clients::Neighbour;

  void append(std::vector<std::uint8_t>& out, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    out.insert(out.end(), bytes, bytes + size);
  }

  void pad(std::vector<std::uint8_t>& out) {
    while (out.size() % NLMSG_ALIGNTO != 0) {
      out.push_back(0);
    }
  }

  void attribute(std::vector<std::uint8_t>& out, std::uint16_t type, const void* data, std::size_t size) {
    rtattr header{};
    header.rta_len = static_cast<std::uint16_t>(RTA_LENGTH(size));
    header.rta_type = type;
    append(out, &header, sizeof(header));
    append(out, data, size);
    pad(out);
  }

  struct Entry {
    std::uint8_t family = AF_INET;
    int ifindex = 7;
    std::uint16_t state = NUD_REACHABLE;
    std::optional<std::string> ip;
    std::optional<std::array<std::uint8_t, 6>> mac;
  };

  void message(std::vector<std::uint8_t>& out, const Entry& entry) {
    const std::size_t start = out.size();
    nlmsghdr header{};
    header.nlmsg_type = RTM_NEWNEIGH;
    header.nlmsg_flags = NLM_F_MULTI;
    append(out, &header, sizeof(header));
    ndmsg body{};
    body.ndm_family = entry.family;
    body.ndm_ifindex = entry.ifindex;
    body.ndm_state = entry.state;
    append(out, &body, sizeof(body));
    pad(out);
    if (entry.ip.has_value()) {
      in_addr address{};
      ::inet_pton(AF_INET, entry.ip->c_str(), &address);
      attribute(out, NDA_DST, &address, sizeof(address));
    }
    if (entry.mac.has_value()) {
      attribute(out, NDA_LLADDR, entry.mac->data(), entry.mac->size());
    }
    const auto length = static_cast<std::uint32_t>(out.size() - start);
    std::memcpy(out.data() + start, &length, sizeof(length));
  }

  void done(std::vector<std::uint8_t>& out) {
    nlmsghdr header{};
    header.nlmsg_type = NLMSG_DONE;
    header.nlmsg_len = sizeof(header);
    append(out, &header, sizeof(header));
  }

  std::vector<Neighbour> parse(const std::vector<std::uint8_t>& batch, std::uint32_t ifindex, bool* finished = nullptr) {
    std::vector<Neighbour> neighbours;
    const bool end = hotspot_clients::parseNeighbourBatch(batch, ifindex, neighbours);
    if (finished != nullptr) {
      *finished = end;
    }
    return neighbours;
  }

} // namespace

TEST_MAIN(hotspot_clients) {
  // Leases: expiry, MAC, address, host name, client id.
  {
    const auto leases = hotspot_clients::parseLeases(
        "1765900000 AA:bb:cc:dd:ee:01 10.42.0.23 phone-of-sam 01:aa:bb:cc:dd:ee:01\n"
        "0 aa:bb:cc:dd:ee:02 10.42.0.24 * *\n"
        "duid 00:01:00:01:2b:7c:44:f1:aa:bb:cc:dd:ee:03\n"
        "1765900001 aa:bb:cc:dd:ee:04 10.42.0.25 tablet\n");
    TEST_CHECK(leases.size() == 3);
    TEST_CHECK(leases[0].mac == "aa:bb:cc:dd:ee:01");
    TEST_CHECK(leases[0].ip == "10.42.0.23");
    TEST_CHECK(leases[0].name == "phone-of-sam");
    TEST_CHECK(leases[1].mac == "aa:bb:cc:dd:ee:02");
    TEST_CHECK(leases[1].name.empty());
    TEST_CHECK(leases[2].name == "tablet");
  }
  // Malformed lines are skipped: bad expiry, short MAC, bad address, too few fields, control bytes, no newline.
  {
    const auto leases = hotspot_clients::parseLeases(
        "soon aa:bb:cc:dd:ee:01 10.42.0.23 a\n"
        "1 aa:bb:cc:dd:ee 10.42.0.23 b\n"
        "1 aa:bb:cc:dd:ee:gg 10.42.0.23 c\n"
        "1 aa-bb-cc-dd-ee-01 10.42.0.23 d\n"
        "1 aa:bb:cc:dd:ee:05 10.42.0.999 e\n"
        "1 aa:bb:cc:dd:ee:06 10.42.0.26\n"
        "1 aa:bb:cc:dd:ee:07\n"
        "\n"
        "   \n"
        "1 aa:bb:cc:dd:ee:08 10.42.0.28 bad\x01name\n"
        "1 aa:bb:cc:dd:ee:09 10.42.0.29 last");
    TEST_CHECK(leases.size() == 1);
    TEST_CHECK(leases[0].mac == "aa:bb:cc:dd:ee:09");
    TEST_CHECK(leases[0].name == "last");
    TEST_CHECK(hotspot_clients::parseLeases("").empty());
    TEST_CHECK(hotspot_clients::parseLeases(std::string(5000, 'x')).empty());
  }

  // Neighbour batch: the interface, the family, the state and complete entries only.
  {
    std::vector<std::uint8_t> batch;
    message(batch, {.ip = "10.42.0.23", .mac = std::array<std::uint8_t, 6>{0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01}});
    message(batch, {.ifindex = 9, .ip = "10.42.0.30", .mac = std::array<std::uint8_t, 6>{0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x0a}});
    message(batch, {.family = AF_INET6, .ip = "10.42.0.31", .mac = std::array<std::uint8_t, 6>{0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x0b}});
    message(batch, {.state = NUD_FAILED, .ip = "10.42.0.32"});
    message(batch, {.state = NUD_INCOMPLETE, .ip = "10.42.0.33"});
    message(batch, {.state = NUD_STALE, .ip = "10.42.0.24", .mac = std::array<std::uint8_t, 6>{0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x02}});
    message(batch, {.state = NUD_REACHABLE, .ip = "10.42.0.34"});
    message(batch, {.state = NUD_REACHABLE, .mac = std::array<std::uint8_t, 6>{0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x0c}});
    bool finished = true;
    auto neighbours = parse(batch, 7, &finished);
    TEST_CHECK(!finished);
    TEST_CHECK(neighbours.size() == 2);
    TEST_CHECK(neighbours[0].ip == "10.42.0.23" && neighbours[0].mac == "aa:bb:cc:dd:ee:01");
    TEST_CHECK(neighbours[1].ip == "10.42.0.24" && neighbours[1].mac == "aa:bb:cc:dd:ee:02");

    done(batch);
    neighbours = parse(batch, 7, &finished);
    TEST_CHECK(finished);
    TEST_CHECK(neighbours.size() == 2);
  }
  // A truncated or damaged batch ends the dump without reading past its end.
  {
    std::vector<std::uint8_t> batch;
    message(batch, {.ip = "10.42.0.23", .mac = std::array<std::uint8_t, 6>{0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01}});
    for (std::size_t size = 0; size < batch.size(); ++size) {
      std::vector<std::uint8_t> cut(batch.begin(), batch.begin() + static_cast<std::ptrdiff_t>(size));
      bool finished = false;
      TEST_CHECK(parse(cut, 7, &finished).empty());
    }
    std::vector<std::uint8_t> huge = batch;
    const std::uint32_t length = 0xFFFFFFF0U;
    std::memcpy(huge.data(), &length, sizeof(length));
    bool finished = false;
    TEST_CHECK(parse(huge, 7, &finished).empty());
    TEST_CHECK(finished);
  }

  // Join: one client per MAC, ordered by MAC, named from its lease; a lease without a neighbour adds nobody.
  {
    const std::vector<Neighbour> neighbours = {
        {.mac = "aa:bb:cc:dd:ee:02", .ip = "10.42.0.24"},
        {.mac = "aa:bb:cc:dd:ee:01", .ip = "10.42.0.23"},
        {.mac = "aa:bb:cc:dd:ee:01", .ip = "10.42.0.99"},
        {.mac = "aa:bb:cc:dd:ee:03", .ip = "10.42.0.25"},
    };
    const std::vector<Lease> leases = {
        {.mac = "aa:bb:cc:dd:ee:01", .ip = "10.42.0.23", .name = "laptop"},
        {.mac = "aa:bb:cc:dd:ee:02", .ip = "10.42.0.24", .name = ""},
        {.mac = "aa:bb:cc:dd:ee:09", .ip = "10.42.0.29", .name = "gone"},
    };
    const std::vector<Client> clients = hotspot_clients::join(neighbours, leases);
    TEST_CHECK(clients.size() == 3);
    TEST_CHECK(clients[0] == (Client{.mac = "aa:bb:cc:dd:ee:01", .ip = "10.42.0.23", .name = "laptop"}));
    TEST_CHECK(clients[1] == (Client{.mac = "aa:bb:cc:dd:ee:02", .ip = "10.42.0.24", .name = std::nullopt}));
    TEST_CHECK(clients[2] == (Client{.mac = "aa:bb:cc:dd:ee:03", .ip = "10.42.0.25", .name = std::nullopt}));
    TEST_CHECK(hotspot_clients::join({}, leases).empty());
  }

  // An unknown interface has no clients.
  TEST_CHECK(hotspot_clients::read("nonexistent-if0").empty());

  return 0;
}
