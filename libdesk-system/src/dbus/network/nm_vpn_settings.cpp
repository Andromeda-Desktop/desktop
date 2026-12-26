#include "dbus/network/nm_vpn_settings.h"

#include "dbus/network/vpn_notes.h"

#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <linux/fib_rules.h>
#include <linux/rtnetlink.h>
#include <map>
#include <netinet/in.h>
#include <sdbus-c++/Error.h>
#include <sys/socket.h>
#include <utility>

namespace nm_vpn_settings {

  namespace {

    using Dict = std::map<std::string, sdbus::Variant>;
    using StringMap = std::map<std::string, std::string>;

    constexpr auto kOpenVpnService = "org.freedesktop.NetworkManager.openvpn";
    constexpr std::size_t kInterfaceNameMax = 15;
    // NMSettingSecretFlags: 0 keeps the secret with the profile, 2 asks at each connect.
    constexpr auto kSaved = "0";
    constexpr auto kAskEachTime = "2";
    // NetworkManager gives a VPN's own default route the metric 50 and every other device's 100 or more.
    constexpr std::uint32_t kBlockMetric = 51;
    // Behind the rules NetworkManager makes for WireGuard (below 31766), before the main table (32766).
    constexpr std::uint32_t kBlockPriority = 31800;
    // wg-quick's and NetworkManager's first mark.
    constexpr std::uint32_t kFirstMark = 51820;
    constexpr std::uint32_t kMarks = 500;

    template <typename T>
    std::optional<T> valueOf(const nm_profile::Settings& settings, const std::string& setting, const std::string& key) {
      const auto group = settings.find(setting);
      if (group == settings.end()) {
        return std::nullopt;
      }
      const auto value = group->second.find(key);
      if (value == group->second.end()) {
        return std::nullopt;
      }
      try {
        return value->second.get<T>();
      } catch (const sdbus::Error&) {
        return std::nullopt;
      }
    }

    template <typename T> std::optional<T> valueOf(const Dict& dict, const std::string& key) {
      const auto value = dict.find(key);
      if (value == dict.end()) {
        return std::nullopt;
      }
      try {
        return value->second.get<T>();
      } catch (const sdbus::Error&) {
        return std::nullopt;
      }
    }

    std::vector<std::string> split(const std::string& text, std::string_view separators) {
      std::vector<std::string> out;
      std::size_t start = 0;
      while (start <= text.size()) {
        const std::size_t end = std::min(text.find_first_of(separators, start), text.size());
        if (end > start) {
          out.push_back(text.substr(start, end - start));
        }
        start = end + 1;
      }
      return out;
    }

    std::vector<Dict>
    dictsOf(const nm_profile::Settings& settings, const std::string& setting, const std::string& key) {
      return valueOf<std::vector<Dict>>(settings, setting, key).value_or(std::vector<Dict>{});
    }

    bool isBlockRoute(const Dict& route) {
      const std::string type = valueOf<std::string>(route, "type").value_or("unicast");
      return (type == "unreachable" || type == "blackhole" || type == "prohibit")
          && valueOf<std::string>(route, "dest") == "::"
          && valueOf<std::uint32_t>(route, "prefix") == 0U;
    }

    bool isBlockRule(const Dict& rule) {
      const auto action = valueOf<std::uint8_t>(rule, "action");
      return action == FR_ACT_UNREACHABLE || action == FR_ACT_BLACKHOLE || action == FR_ACT_PROHIBIT;
    }

    bool blocksIpv6(const nm_profile::Settings& settings) {
      return std::ranges::any_of(dictsOf(settings, "ipv6", "route-data"), isBlockRoute)
          || std::ranges::any_of(dictsOf(settings, "ipv6", "routing-rules"), isBlockRule);
    }

    // A VPN without IPv6 leaves the computer's own IPv6 as it is, so most websites would be reached around it. While
    // the VPN is on, IPv6 that it does not take ends at once then, and programs use IPv4. IPv6 of the VPN and of
    // devices nearby still works: their routes are preferred.
    void setIpv6Block(nm_profile::Settings& settings, bool block) {
      std::vector<Dict> routes = dictsOf(settings, "ipv6", "route-data");
      std::erase_if(routes, isBlockRoute);
      if (block) {
        routes.push_back({
            {"dest", sdbus::Variant{std::string("::")}},
            {"prefix", sdbus::Variant{std::uint32_t{0}}},
            {"metric", sdbus::Variant{kBlockMetric}},
            {"type", sdbus::Variant{std::string("unreachable")}},
        });
      }
      if (routes.empty()) {
        settings["ipv6"].erase("route-data");
      } else {
        settings["ipv6"]["route-data"] = sdbus::Variant{std::move(routes)};
      }
    }

    // The same for WireGuard. Its own packets to a server with an IPv6 address go out beside the VPN, marked, so here
    // rules block everything that has no mark. After them the main table still decides, but not by a default route.
    void blockIpv6AroundWireguard(nm_profile::Settings& settings, const std::string& uuid) {
      std::uint32_t mark = valueOf<std::uint32_t>(settings, "wireguard", "fwmark").value_or(0);
      if (mark == 0) {
        // It is the number of a routing table too, so two VPNs should not share it.
        mark = kFirstMark + static_cast<std::uint32_t>(std::hash<std::string>{}(uuid) % kMarks);
        settings["wireguard"]["fwmark"] = sdbus::Variant{mark};
      }
      std::vector<Dict> rules = dictsOf(settings, "ipv6", "routing-rules");
      rules.push_back({
          {"family", sdbus::Variant{std::int32_t{AF_INET6}}},
          {"priority", sdbus::Variant{kBlockPriority}},
          {"action", sdbus::Variant{std::uint8_t{FR_ACT_TO_TBL}}},
          {"table", sdbus::Variant{std::uint32_t{RT_TABLE_MAIN}}},
          {"suppress-prefixlength", sdbus::Variant{std::int32_t{0}}},
      });
      rules.push_back({
          {"family", sdbus::Variant{std::int32_t{AF_INET6}}},
          {"priority", sdbus::Variant{kBlockPriority + 1}},
          {"action", sdbus::Variant{std::uint8_t{FR_ACT_UNREACHABLE}}},
          {"invert", sdbus::Variant{true}},
          {"fwmark", sdbus::Variant{mark}},
          {"fwmask", sdbus::Variant{std::uint32_t{0xFFFFFFFF}}},
      });
      settings["ipv6"]["routing-rules"] = sdbus::Variant{std::move(rules)};
    }

    std::vector<std::string> allowedIps(const nm_profile::Settings& settings) {
      std::vector<std::string> ranges;
      for (const Dict& peer : dictsOf(settings, "wireguard", "peers")) {
        std::ranges::move(
            valueOf<std::vector<std::string>>(peer, "allowed-ips").value_or(std::vector<std::string>{}),
            std::back_inserter(ranges)
        );
      }
      return ranges;
    }

    // WireGuard's peers can take all of IPv6 without the VPN giving this computer an IPv6 address: NetworkManager then
    // leaves IPv6 alone.
    bool wireguardCarriesIpv6(const nm_profile::Settings& settings) {
      return wireguard_config::takeAll(allowedIps(settings), true)
          && valueOf<std::string>(settings, "ipv6", "method") == "manual";
    }

    // The key of the plugin's data that holds the user name. Plugins refuse a key they do not know, so of another kind
    // of VPN only one that is already there counts; empty when there is none.
    std::string userNameKey(VpnKind kind, const StringMap& data) {
      if (kind == VpnKind::OpenVpn) {
        return "username";
      }
      for (const char* key : {"user", "username"}) {
        if (data.contains(key)) {
          return key;
        }
      }
      return {};
    }

    // NetworkManager's "dns" keys: IPv4 as a network-order number, IPv6 as 16 bytes.
    void setDns(nm_profile::Settings& settings, const std::vector<std::string>& servers) {
      std::vector<std::uint32_t> v4;
      std::vector<std::vector<std::uint8_t>> v6;
      for (const std::string& server : servers) {
        std::uint32_t address4 = 0;
        std::array<std::uint8_t, sizeof(in6_addr)> address6{};
        if (::inet_pton(AF_INET, server.c_str(), &address4) == 1) {
          v4.push_back(address4);
        } else if (::inet_pton(AF_INET6, server.c_str(), address6.data()) == 1) {
          v6.emplace_back(address6.begin(), address6.end());
        }
      }
      // NetworkManager refuses a DNS server of a family that the VPN does not have.
      const auto has = [&settings](const char* family) {
        return valueOf<std::string>(settings, family, "method").value_or("disabled") != "disabled";
      };
      if (!v4.empty() && has("ipv4")) {
        settings["ipv4"]["dns"] = sdbus::Variant{std::move(v4)};
      }
      if (!v6.empty() && has("ipv6")) {
        settings["ipv6"]["dns"] = sdbus::Variant{std::move(v6)};
      }
    }

    void setDnsSearch(nm_profile::Settings& settings, const std::vector<std::string>& domains) {
      if (domains.empty()) {
        return;
      }
      for (const char* family : {"ipv4", "ipv6"}) {
        const auto method = valueOf<std::string>(settings, family, "method");
        if (method.has_value() && *method != "disabled") {
          settings[family]["dns-search"] = sdbus::Variant{domains};
        }
      }
    }

    void wireguardSettings(
        nm_profile::Settings& settings, const wireguard_config::Config& config, const std::string& interfaceName
    ) {
      settings["connection"]["type"] = sdbus::Variant{std::string("wireguard")};
      settings["connection"]["interface-name"] = sdbus::Variant{interfaceName};
      auto& wireguard = settings["wireguard"];
      wireguard["private-key"] = sdbus::Variant{config.privateKey};
      if (config.listenPort != 0) {
        wireguard["listen-port"] = sdbus::Variant{std::uint32_t{config.listenPort}};
      }
      if (config.fwmark != 0) {
        wireguard["fwmark"] = sdbus::Variant{config.fwmark};
      }
      if (config.mtu != 0) {
        wireguard["mtu"] = sdbus::Variant{config.mtu};
      }
      std::vector<Dict> peers;
      for (const auto& peer : config.peers) {
        Dict entry;
        entry["public-key"] = sdbus::Variant{peer.publicKey};
        if (!peer.presharedKey.empty()) {
          entry["preshared-key"] = sdbus::Variant{peer.presharedKey};
          entry["preshared-key-flags"] = sdbus::Variant{std::uint32_t{0}};
        }
        if (!peer.endpoint.empty()) {
          entry["endpoint"] = sdbus::Variant{peer.endpoint};
        }
        if (peer.keepalive != 0) {
          entry["persistent-keepalive"] = sdbus::Variant{std::uint32_t{peer.keepalive}};
        }
        std::vector<std::string> allowed;
        std::ranges::transform(peer.allowedIps, std::back_inserter(allowed), &wireguard_config::Cidr::text);
        entry["allowed-ips"] = sdbus::Variant{std::move(allowed)};
        peers.push_back(std::move(entry));
      }
      wireguard["peers"] = sdbus::Variant{std::move(peers)};

      for (const bool v6 : {false, true}) {
        std::vector<Dict> addresses;
        for (const auto& address : config.addresses) {
          if (address.v6 == v6) {
            addresses.push_back(
                {{"address", sdbus::Variant{address.address}}, {"prefix", sdbus::Variant{address.prefix}}}
            );
          }
        }
        auto& family = settings[v6 ? "ipv6" : "ipv4"];
        family["method"] = sdbus::Variant{std::string(addresses.empty() ? "disabled" : "manual")};
        if (!addresses.empty()) {
          family["address-data"] = sdbus::Variant{std::move(addresses)};
        }
      }
      setDns(settings, config.dns);
      // wg-quick gives the VPN's DNS servers every name; "~" says the same to NetworkManager.
      std::vector<std::string> domains = config.dnsSearch;
      if (!config.dns.empty() && (config.takesEverything() || wireguard_config::takeAll(allowedIps(settings), true))) {
        domains.insert(domains.begin(), "~");
      }
      setDnsSearch(settings, domains);
    }

    void openVpnSettings(nm_profile::Settings& settings, const OpenVpnDraft& draft, bool everything) {
      settings["connection"]["type"] = sdbus::Variant{std::string("vpn")};
      StringMap data = draft.profile.data;
      StringMap secrets = draft.profile.secrets;
      if (draft.asksSignIn) {
        if (!draft.userName.empty()) {
          data["username"] = draft.userName;
        }
        const bool save = !draft.password.empty() && !draft.codeQuestion.has_value();
        data["password-flags"] = save ? kSaved : kAskEachTime;
        if (save) {
          secrets["password"] = draft.password;
        }
      }
      // A key's own password is asked for once and then kept with the profile.
      if (data.contains("cert-pass-flags")) {
        data["cert-pass-flags"] = kSaved;
      }
      auto& vpn = settings["vpn"];
      vpn["service-type"] = sdbus::Variant{std::string(kOpenVpnService)};
      vpn["data"] = sdbus::Variant{std::move(data)};
      if (!secrets.empty()) {
        vpn["secrets"] = sdbus::Variant{std::move(secrets)};
      }
      for (const bool v6 : {false, true}) {
        auto& family = settings[v6 ? "ipv6" : "ipv4"];
        family["method"] = sdbus::Variant{std::string("auto")};
        family["never-default"] = sdbus::Variant{!everything};
        std::vector<Dict> routes;
        for (const auto& route : v6 ? draft.profile.routes6 : draft.profile.routes4) {
          Dict entry{{"dest", sdbus::Variant{route.address}}, {"prefix", sdbus::Variant{route.prefix}}};
          if (!route.nextHop.empty()) {
            entry["next-hop"] = sdbus::Variant{route.nextHop};
          }
          if (route.metric >= 0) {
            entry["metric"] = sdbus::Variant{static_cast<std::uint32_t>(route.metric)};
          }
          routes.push_back(std::move(entry));
        }
        if (!routes.empty()) {
          family["route-data"] = sdbus::Variant{std::move(routes)};
        }
      }
      setIpv6Block(settings, everything);
      setDns(settings, draft.dns);
      setDnsSearch(settings, draft.dnsSearch);
    }

    std::string cidrText(const std::string& address, std::uint32_t prefix) {
      return address + "/" + std::to_string(prefix);
    }

  } // namespace

  nm_profile::Settings fromDraft(const VpnDraft& draft, const std::string& login, const std::string& interfaceName) {
    nm_profile::Settings settings;
    auto& connection = settings["connection"];
    connection["id"] = sdbus::Variant{draft.name};
    connection["uuid"] = sdbus::Variant{draft.uuid};
    connection["autoconnect"] = sdbus::Variant{false};
    connection["permissions"] = sdbus::Variant{std::vector<std::string>{"user:" + login + ":"}};
    if (const auto* config = std::get_if<wireguard_config::Config>(&draft.config)) {
      wireguardSettings(settings, *config, interfaceName);
      if (config->takesEverything() && !wireguardCarriesIpv6(settings)) {
        blockIpv6AroundWireguard(settings, draft.uuid);
      }
    } else {
      openVpnSettings(settings, std::get<OpenVpnDraft>(draft.config), draft.everything);
    }
    return settings;
  }

  std::string interfaceName(std::string_view vpnName, const std::vector<std::string>& taken) {
    std::string base = "wg-";
    for (const unsigned char c : vpnName) {
      if (base.size() < kInterfaceNameMax && std::isalnum(c) != 0) {
        base.push_back(static_cast<char>(std::tolower(c)));
      }
    }
    if (base == "wg-") {
      base = "wg";
    }
    std::string name = base == "wg" ? "wg0" : base;
    for (int i = 1; std::ranges::contains(taken, name); ++i) {
      const std::string number = std::to_string(i);
      name = base.substr(0, kInterfaceNameMax - number.size()) + number;
    }
    return name;
  }

  std::optional<VpnKind> kindOf(const nm_profile::Settings& settings) {
    const auto type = valueOf<std::string>(settings, "connection", "type");
    if (type == "wireguard") {
      return VpnKind::WireGuard;
    }
    if (type != "vpn" && !settings.contains("vpn")) {
      return std::nullopt;
    }
    return valueOf<std::string>(settings, "vpn", "service-type") == kOpenVpnService ? VpnKind::OpenVpn : VpnKind::Other;
  }

  std::optional<VpnDetails>
  details(const std::string& path, const nm_profile::Settings& settings, const std::string& login) {
    const auto kind = kindOf(settings);
    if (!kind.has_value()) {
      return std::nullopt;
    }
    VpnDetails out;
    out.path = path;
    out.kind = *kind;
    out.uuid = valueOf<std::string>(settings, "connection", "uuid").value_or("");
    const vpn_notes::Notes notes = vpn_notes::read(out.uuid);
    out.turnOn = notes.turnOn;
    out.name = valueOf<std::string>(settings, "connection", "id").value_or("");
    const auto permissions = valueOf<std::vector<std::string>>(settings, "connection", "permissions");
    out.ownedByUser = permissions.has_value()
        && permissions->size() == 1
        && (permissions->front() == "user:" + login + ":" || permissions->front() == "user:" + login);

    if (out.kind == VpnKind::WireGuard) {
      for (const Dict& peer : dictsOf(settings, "wireguard", "peers")) {
        if (const auto endpoint = valueOf<std::string>(peer, "endpoint")) {
          out.servers.push_back(*endpoint);
        }
      }
      std::vector<std::string> ranges = allowedIps(settings);
      out.everything = wireguard_config::takeAll(ranges, false);
      if (out.everything) {
        out.ipv6Around = !wireguardCarriesIpv6(settings) && !blocksIpv6(settings);
      } else {
        out.networks = std::move(ranges);
      }
      return out;
    }

    const StringMap data = valueOf<StringMap>(settings, "vpn", "data").value_or(StringMap{});
    const std::string userKey = userNameKey(out.kind, data);
    const auto text = [&data](const std::string& key) {
      const auto it = data.find(key);
      return it != data.end() ? it->second : std::string{};
    };
    out.canChooseTraffic = true;
    out.everything = !valueOf<bool>(settings, "ipv4", "never-default").value_or(false);
    out.ipv6Around = out.everything && !blocksIpv6(settings);
    out.servers = split(text(out.kind == VpnKind::OpenVpn ? "remote" : "gateway"), ", ");
    out.asksSignIn = out.kind == VpnKind::OpenVpn ? text("connection-type").starts_with("password") : !userKey.empty();
    out.asksCode = notes.code.has_value();
    out.userName = text(userKey);
    out.savesPassword = out.asksSignIn && (text("password-flags").empty() || text("password-flags") == kSaved);
    if (!out.everything) {
      for (const char* family : {"ipv4", "ipv6"}) {
        for (const Dict& route : dictsOf(settings, family, "route-data")) {
          if (isBlockRoute(route)) {
            continue;
          }
          out.networks.push_back(cidrText(
              valueOf<std::string>(route, "dest").value_or(""), valueOf<std::uint32_t>(route, "prefix").value_or(0)
          ));
        }
      }
    }
    return out;
  }

  void apply(const VpnChange& change, nm_profile::Settings& settings, const nm_profile::Settings& secrets) {
    if (change.name.has_value()) {
      settings["connection"]["id"] = sdbus::Variant{*change.name};
    }
    // NetworkManager tells the routes twice and takes the older form when it gets both, which knows no route type: the
    // block of IPv6 would come back as a route.
    for (const char* family : {"ipv4", "ipv6"}) {
      if (const auto group = settings.find(family); group != settings.end()) {
        group->second.erase("routes");
      }
    }
    const auto kind = kindOf(settings);
    if (kind == VpnKind::WireGuard) {
      if (change.everything == true && !blocksIpv6(settings)) {
        blockIpv6AroundWireguard(settings, valueOf<std::string>(settings, "connection", "uuid").value_or(""));
      }
      return;
    }
    if (change.everything.has_value()) {
      for (const char* family : {"ipv4", "ipv6"}) {
        settings[family]["never-default"] = sdbus::Variant{!*change.everything};
      }
      setIpv6Block(settings, *change.everything);
    }
    if (!change.userName.has_value() && !change.password.has_value()) {
      return;
    }
    StringMap data = valueOf<StringMap>(settings, "vpn", "data").value_or(StringMap{});
    if (const std::string key = userNameKey(kind.value_or(VpnKind::Other), data);
        change.userName.has_value() && !key.empty()) {
      data[key] = *change.userName;
    }
    if (change.password.has_value()) {
      const std::string uuid = valueOf<std::string>(settings, "connection", "uuid").value_or("");
      const bool save = !change.password->empty() && !vpn_notes::read(uuid).code.has_value();
      StringMap saved = valueOf<StringMap>(secrets, "vpn", "secrets").value_or(StringMap{});
      data["password-flags"] = save ? kSaved : kAskEachTime;
      if (save) {
        saved["password"] = *change.password;
      } else {
        saved.erase("password");
      }
      settings["vpn"]["secrets"] = sdbus::Variant{std::move(saved)};
    }
    settings["vpn"]["data"] = sdbus::Variant{std::move(data)};
  }

} // namespace nm_vpn_settings
