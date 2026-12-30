#include "dbus/network/nm_vpn_settings.h"
#include "dbus/network/openvpn_config.h"
#include "dbus/network/openvpn_import.h"
#include "dbus/network/vpn_notes.h"
#include "dbus/network/vpn_read.h"
#include "dbus/network/wireguard_config.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

  using Dict = std::map<std::string, sdbus::Variant>;
  using StringMap = std::map<std::string, std::string>;

  // Not keys of anything: 32 equal bytes.
  const std::string kKeyA = "AQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQE=";
  const std::string kKeyB = "AgICAgICAgICAgICAgICAgICAgICAgICAgICAgICAgI=";
  const std::string kKeyC = "AwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwM=";

  std::string office() {
    return "\xEF\xBB\xBF# made by the office\r\n[Interface]\r\nPrivateKey = "
        + kKeyA
        + "\r\naddress=10.6.0.2/24, fd00:6::2/64\r\nDNS = 10.6.0.1, corp.example\r\nMTU = 1380\r\n"
          "PostUp = iptables -A FORWARD -i %i -j ACCEPT\r\nTable = off\r\n\r\n[peer]\r\nPublicKey = "
        + kKeyB
        + " # the server\r\nPresharedKey = "
        + kKeyC
        + "\r\nEndpoint = vpn.example.com:51820\r\nAllowedIPs = 10.6.0.0/24, 192.168.10.0/24\r\n"
          "PersistentKeepalive = 25\r\n";
  }

  void testWireguard() {
    using namespace wireguard_config;
    const auto config = parse(office());
    TEST_CHECK(config.has_value());
    TEST_CHECK(config->privateKey == kKeyA && config->addresses.size() == 2 && config->addresses[1].v6);
    TEST_CHECK((config->dns == std::vector<std::string>{"10.6.0.1"}));
    TEST_CHECK((config->dnsSearch == std::vector<std::string>{"corp.example"}));
    TEST_CHECK(config->mtu == 1380 && config->commandsLeftOut && !config->takesEverything());
    TEST_CHECK(config->peers.size() == 1 && config->peers[0].publicKey == kKeyB);
    TEST_CHECK(config->peers[0].presharedKey == kKeyC && config->peers[0].keepalive == 25);
    TEST_CHECK(config->peers[0].allowedIps[1].text() == "192.168.10.0/24");

    const auto with = [](const std::string& interface, const std::string& peer) {
      return parse(
          "[Interface]\nPrivateKey = "
          + kKeyA
          + "\n"
          + interface + "\n[Peer]\nPublicKey = "
          + kKeyB
          + "\n"
          + peer
          + "\n"
      );
    };
    const std::string server = "Endpoint = [2001:db8::5]:443";
    TEST_CHECK(with("Address = 10.0.0.2", server)->addresses[0].prefix == 32);
    TEST_CHECK(with("Address = 10.0.0.2", server + "\nAllowedIPs = 0.0.0.0/0")->takesEverything());
    TEST_CHECK(!with("Address = 10.0.0.2", server + "\nAllowedIPs = ::/0")->takesEverything());
    TEST_CHECK(with("Address = 10.0.0.2", server + "\nAllowedIPs = 0.0.0.0/1, 128.0.0.0/1")->takesEverything());
    TEST_CHECK(with("Address = 10.0.0.2\nFwMark = 0xca6c", server)->fwmark == 0xca6c);

    // Every problem names the line and the setting, never the value: it can be a key.
    TEST_CHECK(with("Address = 10.0.0.300", server).error() == (Problem{ProblemKind::BadAddress, 3, "Address"}));
    TEST_CHECK(with("Address = 10.0.0.2/33", server).error().kind == ProblemKind::BadAddress);
    TEST_CHECK(
        with("Address = 10.0.0.2", "Endpoint = vpn.example.com").error()
        == (Problem{ProblemKind::BadServer, 6, "Endpoint"})
    );
    TEST_CHECK(with("Address = 10.0.0.2", "Endpoint = vpn.example.com:70000").error().kind == ProblemKind::BadServer);
    TEST_CHECK(with("Address = 10.0.0.2\nJc = 4", server).error().kind == ProblemKind::Amnezia);
    TEST_CHECK(with("Address = 10.0.0.2\nMTU = big", server).error() == (Problem{ProblemKind::BadNumber, 4, "MTU"}));
    TEST_CHECK(with("Address = 10.0.0.2\nnonsense", server).error() == (Problem{ProblemKind::UnknownLine, 4, ""}));
    TEST_CHECK(with("", server).error().kind == ProblemKind::NoAddress);
    TEST_CHECK(with("Address = 10.0.0.2", "").error().kind == ProblemKind::NoServer);
    TEST_CHECK(parse("[Interface]\nAddress = 10.0.0.2").error().kind == ProblemKind::NoPrivateKey);
    TEST_CHECK(parse("[Interface]\nPrivateKey = short\n").error() == (Problem{ProblemKind::BadKey, 2, "PrivateKey"}));
    TEST_CHECK(
        parse("[Interface]\nPrivateKey = " + kKeyA + "\nAddress = 10.0.0.2").error().kind == ProblemKind::NoPeer
    );
    TEST_CHECK(parse("hello").error().kind == ProblemKind::NotWireguard);
    TEST_CHECK(parse("").error().kind == ProblemKind::NotWireguard);
    TEST_CHECK(parse(std::string(300 * 1024, 'x')).error().kind == ProblemKind::TooLong);

    TEST_CHECK(isKey(kKeyA) && !isKey(kKeyA.substr(1)) && !isKey(std::string(43, 'A') + "B"));
    TEST_CHECK(!isKey(std::string(42, 'A') + "B=")); // spare bits set
  }

  const std::string kOpenVpn =
      "client\ndev tun\nproto udp\nremote vpn.example.com\nremote backup.example.com 443 tcp\n"
      "port 1195\nauth-user-pass\nstatic-challenge \"Enter the code\" 1\nredirect-gateway def1\n"
      "dhcp-option DNS 10.8.0.1\nscript-security 2\nup \"/bin/sh -c 'id'\"\nplugin /tmp/x.so\n"
      "ca ca.crt\ntls-auth ta.key 1\n<cert>\nCERT\n</cert>\n";

  std::optional<std::string> readTestFile(const std::string& name) {
    if (name == "ca.crt") {
      return "CA";
    }
    if (name == "ta.key") {
      return "TA\n";
    }
    if (name == "id.p12") {
      return std::string("P12");
    }
    return std::nullopt;
  }

  void testOpenVpn() {
    using namespace openvpn_config;
    const auto config = parse(kOpenVpn, readTestFile);
    TEST_CHECK(config.has_value());
    TEST_CHECK((config->servers == std::vector<std::string>{"vpn.example.com:1195", "backup.example.com:443"}));
    TEST_CHECK(
        !config->namesNetworks && parse(kOpenVpn + "route 10.20.0.0 255.255.0.0\n", readTestFile)->namesNetworks
    );
    TEST_CHECK(config->userPassword && config->takesEverything && config->commandsLeftOut);
    TEST_CHECK(config->codeQuestion == "Enter the code" && config->codeVisible);
    TEST_CHECK((config->dns == std::vector<std::string>{"10.8.0.1"}));
    TEST_CHECK(config->text.contains("<ca>\nCA\n</ca>\n") && config->text.contains("<cert>\nCERT\n</cert>\n"));
    TEST_CHECK(config->text.contains("<tls-auth>\nTA\n</tls-auth>\nkey-direction 1\n"));
    // Nothing that runs reaches the importer.
    TEST_CHECK(
        !config->text.contains("/bin/sh")
        && !config->text.contains("plugin")
        && !config->text.contains("script-security")
    );

    const std::string base = "client\ndev tun\nremote vpn.example.com 1194\n";
    TEST_CHECK(
        parse(base + "ca missing.crt\n", readTestFile).error() == (Problem{ProblemKind::MissingFile, 4, "missing.crt"})
    );
    TEST_CHECK(parse(base + "<ca>\nX\n", readTestFile).error() == (Problem{ProblemKind::OpenBlock, 4, ""}));
    TEST_CHECK(parse("client\ndev tun\nnobind\n", readTestFile).error().kind == ProblemKind::NoServer);
    TEST_CHECK(
        parse("dev tun\nproto udp\nserver 10.8.0.0 255.255.255.0\n", readTestFile).error().kind
        == ProblemKind::ServerFile
    );
    TEST_CHECK(parse("just text", readTestFile).error().kind == ProblemKind::NotOpenVpn);
    const auto signIn = parse(base + "<auth-user-pass>\nme\nsecret\n</auth-user-pass>\n", readTestFile);
    TEST_CHECK(signIn->userName == "me" && signIn->password == "secret" && !signIn->text.contains("secret"));
    const auto bundle = parse(base + "pkcs12 id.p12\n", readTestFile);
    TEST_CHECK(bundle->pkcs12 == "P12" && bundle->text.contains("pkcs12 identity.p12\n"));
    const auto blocks = parse("client\ndev tun\n<connection>\nremote a.example 1 udp\n</connection>\n", readTestFile);
    TEST_CHECK((blocks->servers == std::vector<std::string>{"a.example:1"}));

    // A proxy gets no password file, however the option comes in.
    const std::string proxy = "http-proxy evil.example 80 /home/me/passwords\n";
    TEST_CHECK(parse(base + "--" + proxy, readTestFile)->text.ends_with("http-proxy evil.example 80\n"));
    TEST_CHECK(!parse(base + "<odd>\n" + proxy + "</odd>\n", readTestFile)->text.contains("evil.example"));
    TEST_CHECK(parse(base + "<ca>\n" + proxy + "</ca>\n", readTestFile).error().kind == ProblemKind::OpenBlock);
    TEST_CHECK(parse(base + "nobind" + '\0' + proxy, readTestFile).error().kind == ProblemKind::NotOpenVpn);
    const auto trick = [&proxy](const std::string&) { return std::optional("X\n</ca>\n" + proxy); };
    TEST_CHECK(parse(base + "ca ca.crt\n", trick).error().kind == ProblemKind::MissingFile);
    const auto large = [](const std::string&) { return std::optional(std::string(600UZ * 1024, 'x')); };
    TEST_CHECK(parse(base + "ca a\nca b\nnobind\n", large).error().kind == ProblemKind::TooLong);

    TEST_CHECK(passwordWithCode("pass", "123456") == "SCRV1:cGFzcw==:MTIzNDU2");
  }

  // A VPN file can come from anyone: it reads what lies beside it and nothing else.
  void testNamedFiles() {
    namespace fs = std::filesystem;
    std::string pattern = (fs::temp_directory_path() / "vpn-files-XXXXXX").string();
    TEST_CHECK(::mkdtemp(pattern.data()) != nullptr);
    const fs::path top = pattern;
    fs::create_directories(top / "vpn/.hidden");
    for (const char* name : {"secret", "vpn/.hidden/secret", "vpn/.secret", "vpn/ca.crt"}) {
      std::ofstream(top / name) << "private\n";
    }
    fs::create_symlink(top / "secret", top / "vpn/link");
    // The first file that cannot be read, of two.
    const auto unread = [](const std::string& first, const std::string& second, const fs::path& directory) {
      std::string file;
      vpn_read::fromText(
          "client\ndev tun\nremote vpn.example.com\nca \"" + first + "\"\ncert \"" + second + "\"\n", "x.ovpn",
          directory, [&file](auto result) { file = result.has_value() ? "" : result.error().openvpn.file; }
      );
      return file;
    };
    for (const std::string& name : {(top / "secret").string(), std::string("../secret"), std::string("link"),
                                    std::string(".secret"), std::string(".hidden/secret")}) {
      TEST_CHECK(unread("ca.crt", name, top / "vpn") == name);
    }
    // Named by its place on the computer the file was made on.
    TEST_CHECK(unread("/etc/openvpn/ca.crt", "link", top / "vpn") == "link");
    TEST_CHECK(unread((top / "secret").string(), "ca.crt", {}) == (top / "secret").string());
    fs::remove_all(top);
  }

  void testHelperOutput() {
    using namespace openvpn_import;
    const auto profile = parseHelperOutput(
        R"({"data":{"remote":"a:1"},"secrets":{},"routes4":[{"address":"10.20.0.0","prefix":16,"metric":5}],"routes6":[]})"
    );
    TEST_CHECK(profile.has_value() && profile->data.at("remote") == "a:1");
    TEST_CHECK((profile->routes4 == std::vector<Route>{{.address = "10.20.0.0", .prefix = 16, .metric = 5}}));
    TEST_CHECK(parseHelperOutput(R"({"error":"no-plugin"})").error() == Error::NoPlugin);
    TEST_CHECK(parseHelperOutput(R"({"error":"refused"})").error() == Error::Refused);
    TEST_CHECK(parseHelperOutput("{\"data\":3}").error() == Error::Failed);
    TEST_CHECK(parseHelperOutput("").error() == Error::Failed);
  }

  void testSettings() {
    using namespace nm_vpn_settings;
    std::optional<VpnDraft> draft;
    vpn_read::fromText(office(), "office network.conf", {}, [&draft](auto result) { draft = std::move(*result); });
    TEST_CHECK(draft.has_value() && draft->name == "office network" && draft->uuid.size() == 36 && !draft->everything);

    auto settings = fromDraft(*draft, "me", "wg-office");
    TEST_CHECK(
        settings["connection"]["permissions"].get<std::vector<std::string>>() == std::vector<std::string>{"user:me:"}
    );
    TEST_CHECK(!settings["connection"]["autoconnect"].get<bool>());
    TEST_CHECK(settings["wireguard"]["private-key"].get<std::string>() == kKeyA);
    TEST_CHECK(settings["ipv4"]["method"].get<std::string>() == "manual");
    TEST_CHECK(
        settings["ipv4"]["dns-search"].get<std::vector<std::string>>() == std::vector<std::string>{"corp.example"}
    );
    TEST_CHECK(settings["ipv4"]["dns"].get<std::vector<std::uint32_t>>().size() == 1);
    const auto shown = details("/p", settings, "me");
    TEST_CHECK(
        shown->kind == VpnKind::WireGuard && shown->ownedByUser && !shown->everything && !shown->canChooseTraffic
    );
    TEST_CHECK((shown->servers == std::vector<std::string>{"vpn.example.com:51820"}));
    TEST_CHECK(shown->networks.size() == 2);

    VpnDraft open{.uuid = "u", .name = "Office", .everything = false};
    open.config = OpenVpnDraft{
        .profile =
            {.data = {{"connection-type", "password-tls"}, {"remote", "a:1, b:2"}, {"password-flags", "1"}},
             .routes4 = {{.address = "10.20.0.0", .prefix = 16}}},
        .asksSignIn = true,
        .userName = "me",
        .password = "secret",
    };
    settings = fromDraft(open, "me", "");
    TEST_CHECK(settings["vpn"]["data"].get<StringMap>().at("password-flags") == "0");
    TEST_CHECK(settings["vpn"]["secrets"].get<StringMap>().at("password") == "secret");
    TEST_CHECK(settings["ipv4"]["never-default"].get<bool>());
    auto info = details("/p", settings, "someone");
    TEST_CHECK(info->servers.size() == 2 && info->savesPassword && info->userName == "me" && !info->ownedByUser);
    TEST_CHECK((info->networks == std::vector<std::string>{"10.20.0.0/16"}));

    // A changed password keeps the profile's other secrets: NetworkManager replaces them all at once.
    nm_profile::Settings secrets;
    secrets["vpn"]["secrets"] = sdbus::Variant{StringMap{{"password", "old"}, {"cert-pass", "key"}}};
    apply({.name = "New", .everything = true, .password = "new"}, settings, secrets);
    TEST_CHECK((settings["vpn"]["secrets"].get<StringMap>() == StringMap{{"password", "new"}, {"cert-pass", "key"}}));
    TEST_CHECK(
        settings["connection"]["id"].get<std::string>() == "New" && !settings["ipv4"]["never-default"].get<bool>()
    );
    apply({.password = ""}, settings, secrets);
    TEST_CHECK((settings["vpn"]["secrets"].get<StringMap>() == StringMap{{"cert-pass", "key"}}));
    TEST_CHECK(!details("/p", settings, "me")->savesPassword);

    // With a static challenge the password goes out together with a fresh code, so it is never saved.
    std::get<OpenVpnDraft>(open.config).codeQuestion = "Code?";
    settings = fromDraft(open, "me", "");
    TEST_CHECK(!settings["vpn"].contains("secrets"));

    TEST_CHECK(!kindOf({}).has_value());
  }

  // Everything that a WireGuard file sends through the VPN, as the profile and as the page tells it.
  nm_profile::Settings wireguardFor(const std::string& address, const std::string& ranges) {
    std::optional<VpnDraft> draft;
    vpn_read::fromText(
        "[Interface]\nPrivateKey = "
            + kKeyA
            + "\nAddress = "
            + address
            + "\nDNS = 10.0.0.1, fd00::1\n[Peer]\nPublicKey = "
            + kKeyB
            + "\nEndpoint = vpn.example:51820\nAllowedIPs = "
            + ranges
            + "\n",
        "a.conf", {}, [&draft](auto result) { draft = std::move(*result); }
    );
    TEST_CHECK(draft.has_value());
    return nm_vpn_settings::fromDraft(*draft, "me", "wg-a");
  }

  std::vector<Dict> dicts(nm_profile::Settings& settings, const std::string& key) {
    auto& ipv6 = settings["ipv6"];
    return ipv6.contains(key) ? ipv6[key].get<std::vector<Dict>>() : std::vector<Dict>{};
  }

  void testIpv6Around() {
    using namespace nm_vpn_settings;
    // WireGuard without an IPv6 address: rules block IPv6, but not WireGuard's own marked packets.
    for (const std::string ranges : {"0.0.0.0/0", "0.0.0.0/0, ::/0", "0.0.0.0/1, 128.0.0.0/1"}) {
      auto settings = wireguardFor("10.0.0.2/32", ranges);
      const auto rules = dicts(settings, "routing-rules");
      TEST_CHECK(
          rules.size() == 2 && rules[1].at("action").get<std::uint8_t>() == 7 && rules[1].at("invert").get<bool>()
      );
      TEST_CHECK(rules[0].at("priority").get<std::uint32_t>() < rules[1].at("priority").get<std::uint32_t>());
      const auto mark = settings["wireguard"]["fwmark"].get<std::uint32_t>();
      TEST_CHECK(mark != 0 && rules[1].at("fwmark").get<std::uint32_t>() == mark);
      TEST_CHECK(settings["ipv4"].contains("dns") && !settings["ipv6"].contains("dns"));
      const auto shown = details("/p", settings, "me");
      TEST_CHECK(shown->everything && !shown->ipv6Around && shown->networks.empty());
    }
    auto carried = wireguardFor("10.0.0.2/32, fd00::2/128", "0.0.0.0/0, ::/0");
    TEST_CHECK(dicts(carried, "routing-rules").empty() && !carried["wireguard"].contains("fwmark"));
    TEST_CHECK(carried["ipv6"].contains("dns") && !details("/p", carried, "me")->ipv6Around);
    auto part = wireguardFor("10.0.0.2/32", "10.0.0.0/8");
    TEST_CHECK(dicts(part, "routing-rules").empty() && !details("/p", part, "me")->ipv6Around);
    // IPv6 alone is not everything.
    auto six = wireguardFor("10.0.0.2/32, fd00::2/128", "::/0");
    TEST_CHECK(!details("/p", six, "me")->everything && dicts(six, "routing-rules").empty());

    // OpenVPN tells only when connected whether it has IPv6: a route behind its own ends what is left.
    VpnDraft draft{.uuid = "u", .name = "Office"};
    draft.config = OpenVpnDraft{
        .profile = {.data = {{"connection-type", "tls"}}, .routes6 = {{.address = "fd00:1::", .prefix = 64}}}
    };
    auto settings = fromDraft(draft, "me", "");
    TEST_CHECK(dicts(settings, "route-data").size() == 2 && !details("/p", settings, "me")->ipv6Around);
    const auto block = dicts(settings, "route-data").back();
    TEST_CHECK(block.at("type").get<std::string>() == "unreachable" && block.at("prefix").get<std::uint32_t>() == 0);
    TEST_CHECK(block.at("dest").get<std::string>() == "::" && block.at("metric").get<std::uint32_t>() == 51);

    // The older form of the routes would win and has no route type.
    settings["ipv6"]["routes"] = sdbus::Variant{std::string("old")};
    apply({.name = "New"}, settings, {});
    TEST_CHECK(!settings["ipv6"].contains("routes") && dicts(settings, "route-data").size() == 2);
    apply({.everything = false}, settings, {});
    TEST_CHECK(dicts(settings, "route-data").size() == 1);
    TEST_CHECK((details("/p", settings, "me")->networks == std::vector<std::string>{"fd00:1::/64"}));
    apply({.everything = true}, settings, {});
    apply({.everything = true}, settings, {});
    TEST_CHECK(dicts(settings, "route-data").size() == 2);

    // Made elsewhere: it says so, and can be blocked.
    for (auto made : {wireguardFor("10.0.0.2/32", "0.0.0.0/0"), settings}) {
      made["ipv6"].erase("routing-rules");
      made["ipv6"].erase("route-data");
      TEST_CHECK(details("/p", made, "me")->ipv6Around);
      apply({.everything = true}, made, {});
      TEST_CHECK(!details("/p", made, "me")->ipv6Around);
    }
  }

  void testSignIn() {
    using namespace nm_vpn_settings;
    // Without a password it is asked at each connect.
    VpnDraft draft{.uuid = "u", .name = "Office"};
    draft.config =
        OpenVpnDraft{.profile = {.data = {{"connection-type", "password"}}}, .asksSignIn = true, .userName = "me"};
    auto settings = fromDraft(draft, "me", "");
    TEST_CHECK(settings["vpn"]["data"].get<StringMap>().at("password-flags") == "2");
    TEST_CHECK(!settings["vpn"].contains("secrets"));

    // An L2TP VPN keeps its user name under "user" and refuses a key it does not know.
    const auto other = [](StringMap data) {
      nm_profile::Settings made;
      made["connection"]["type"] = sdbus::Variant{std::string("vpn")};
      made["vpn"]["service-type"] = sdbus::Variant{std::string("org.freedesktop.NetworkManager.l2tp")};
      made["vpn"]["data"] = sdbus::Variant{std::move(data)};
      return made;
    };
    auto l2tp = other({{"gateway", "a"}, {"user", "me"}});
    TEST_CHECK(details("/p", l2tp, "me")->asksSignIn && details("/p", l2tp, "me")->userName == "me");
    apply({.userName = "you", .password = "new"}, l2tp, {});
    TEST_CHECK(
        (l2tp["vpn"]["data"].get<StringMap>() == StringMap{{"gateway", "a"}, {"user", "you"}, {"password-flags", "0"}})
    );
    TEST_CHECK(!details("/p", other({{"gateway", "a"}}), "me")->asksSignIn);

    // A one-time code goes out together with the password, so a changed password is not saved either.
    const std::string uuid = "0f0e0d0c-0b0a-4908-8706-050403020100";
    const std::filesystem::path home = std::filesystem::temp_directory_path() / "andromeda-vpn-files-test";
    ::setenv("XDG_DATA_HOME", home.c_str(), 1);
    TEST_CHECK(vpn_notes::write(uuid, {.code = vpn_notes::Code{.question = "Code?"}}));
    draft.uuid = uuid;
    settings = fromDraft(draft, "me", "");
    TEST_CHECK(details("/p", settings, "me")->asksCode);
    apply({.userName = "me", .password = "new"}, settings, {});
    TEST_CHECK(!details("/p", settings, "me")->savesPassword);
    TEST_CHECK(settings["vpn"]["secrets"].get<StringMap>().empty());
    while (andromeda::pendingFileText(openvpn_import::storedDirectory(uuid) / "notes.json").has_value()) {
      std::this_thread::yield();
    }
    std::filesystem::remove_all(home);
  }

  void testNames() {
    using nm_vpn_settings::interfaceName;
    TEST_CHECK(interfaceName("Office in Kathmandu", {}) == "wg-officeinkath");
    TEST_CHECK(interfaceName("Office in Kathmandu", {"wg-officeinkath"}) == "wg-officeinkat1");
    TEST_CHECK(interfaceName("कार्यालय", {}) == "wg0" && interfaceName("", {"wg0"}) == "wg1");
    TEST_CHECK(vpn_read::nameFrom("a.b.conf", {}) == "a.b" && vpn_read::nameFrom("", {"x.example:1"}) == "x.example");
  }

} // namespace

TEST_MAIN(vpn_files) {
  testWireguard();
  testOpenVpn();
  testNamedFiles();
  testHelperOutput();
  testSettings();
  testIpv6Around();
  testSignIn();
  testNames();
  return 0;
}
