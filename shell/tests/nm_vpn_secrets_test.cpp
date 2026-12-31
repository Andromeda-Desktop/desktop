#include "dbus/network/network_types.h"
#include "dbus/network/nm_vpn_secrets.h"
#include "dbus/network/openvpn_import.h"
#include "dbus/network/vpn_notes.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {

  using namespace nm_vpn_secrets;
  using Data = std::map<std::string, std::string>;

  nm_profile::Settings vpn(Data data) {
    nm_profile::Settings settings;
    settings["vpn"]["data"] = sdbus::Variant{std::move(data)};
    return settings;
  }

  std::vector<std::string> keys(const Ask& ask) {
    std::vector<std::string> out;
    for (const Field& field : ask.fields) {
      out.push_back(field.key);
    }
    return out;
  }

  using Keys = std::vector<std::string>;

  void testHints() {
    const auto profile = vpn({{"connection-type", "password"}, {"username", "me"}});
    // OpenVPN's program asks again: the password it had was wrong.
    const Ask again = askFor(profile, kVpnSetting, {"username", "password", "x-vpn-message:A password is required."});
    TEST_CHECK(keys(again) == (Keys{"password"}));
    TEST_CHECK(again.again && again.message.empty() && !again.fields[0].visible);
    TEST_CHECK(!askFor(profile, kVpnSetting, {}).again);

    const Ask code =
        askFor(profile, kVpnSetting, {"x-dynamic-challenge:challenge-response", "x-vpn-message:Enter\nthe  code"});
    TEST_CHECK(keys(code) == (Keys{"challenge-response"}));
    TEST_CHECK(code.fields[0].kind == FieldKind::Code && !code.fields[0].visible);
    TEST_CHECK(code.message == "Enter the  code");
    TEST_CHECK(askFor(profile, kVpnSetting, {"x-dynamic-challenge-echo:challenge-response"}).fields[0].visible);

    // The server writes this text: it stays one short paragraph of whole characters.
    std::string hostile = "x-vpn-message:\x1b[31m\r\n";
    for (int i = 0; i < 400; ++i) {
      hostile += "é";
    }
    const Ask cut = askFor(profile, kVpnSetting, {"x-dynamic-challenge:challenge-response", hostile});
    TEST_CHECK(cut.message.size() <= 243 && !cut.message.contains('\x1b') && !cut.message.contains('\n'));
    TEST_CHECK(cut.message.ends_with("é…"));
  }

  void testDataWithoutHints() {
    const auto ask = [](Data data) { return keys(askFor(vpn(std::move(data)), kVpnSetting, {})); };
    TEST_CHECK(ask({{"connection-type", "password"}, {"username", "me"}}) == (Keys{"password"}));
    TEST_CHECK(ask({{"connection-type", "password-tls"}}) == (Keys{"password"}));
    TEST_CHECK(ask({{"connection-type", "tls"}}) == (Keys{"cert-pass"}));
    TEST_CHECK(
        ask(
            {{"connection-type", "password"}, {"username", "me"}, {"password-flags", "4"}, {"http-proxy-username", "p"}}
        )
        == (Keys{"http-proxy-password"})
    );
    TEST_CHECK(
        ask({{"connection-type", "password"}, {"username", "me"}, {"password-flags", "99999999999999999999"}})
        == (Keys{"password"})
    );
    // Another plugin: its password under the common name.
    TEST_CHECK(ask({{"gateway", "vpn.example"}}) == (Keys{"password"}));
    TEST_CHECK(keys(askFor({}, kVpnSetting, {})) == (Keys{"password"}));
  }

  void testWireguard() {
    const Ask ask = askFor({}, kWireguardSetting, {"private-key", "peers.QUJD.preshared-key"});
    TEST_CHECK(keys(ask) == (Keys{"private-key", "preshared-key"}));
    TEST_CHECK(ask.fields[1].peer == "QUJD");
    TEST_CHECK(keys(askFor({}, kWireguardSetting, {})) == (Keys{"private-key"}));
    TEST_CHECK(keys(askFor({}, kWireguardSetting, {"peers.QUJD.preshared-key"})) == (Keys{"preshared-key"}));

    auto settings = reply(kWireguardSetting, ask, {"key", "shared"});
    TEST_CHECK(settings["wireguard"]["private-key"].get<std::string>() == "key");
    auto peers = settings["wireguard"]["peers"].get<std::vector<std::map<std::string, sdbus::Variant>>>();
    TEST_CHECK(peers.size() == 1 && peers[0]["public-key"].get<std::string>() == "QUJD");
    TEST_CHECK(peers[0]["preshared-key"].get<std::string>() == "shared");
  }

  void testVpnReply() {
    const Ask ask = askFor(vpn({{"connection-type", "password"}}), kVpnSetting, {});
    auto settings = reply(kVpnSetting, ask, {"secret"});
    TEST_CHECK((settings["vpn"]["secrets"].get<Data>() == Data{{"password", "secret"}}));
  }

  void testStaticCode() {
    auto profile = vpn({{"connection-type", "password"}, {"username", "me"}});
    const std::string uuid = "53835520-3f38-4014-8c4e-8067497bc447";
    profile["connection"]["uuid"] = sdbus::Variant{uuid};
    TEST_CHECK(askFor(profile, kVpnSetting, {}).fields.size() == 1);
    // Not under /tmp: a write to memory never counts as one that blocks a loop.
    const std::filesystem::path home = "/var/tmp/andromeda-vpn-secrets-test";
    ::setenv("XDG_DATA_HOME", home.c_str(), 1);
    const andromeda::LoopThreadScope loop;
    const auto blocking = andromeda::blockingLoopWrites();
    const vpn_notes::Notes notes{.code = vpn_notes::Code{.question = "Token?", .visible = true}, .turnOn = VpnTurnOn::Always};
    TEST_CHECK(vpn_notes::write(uuid, notes) && vpn_notes::read(uuid) == notes);
    TEST_CHECK(andromeda::blockingLoopWrites() == blocking);
    TEST_CHECK(!vpn_notes::write("../elsewhere", notes) && vpn_notes::read("../elsewhere") == vpn_notes::Notes{});
    const Ask ask = askFor(profile, kVpnSetting, {});
    TEST_CHECK(ask.fields.size() == 2 && ask.fields[1].kind == FieldKind::Code && ask.fields[1].visible);
    TEST_CHECK(ask.message == "Token?");
    auto settings = reply(kVpnSetting, ask, {"pass", "123456"});
    TEST_CHECK((settings["vpn"]["secrets"].get<Data>() == Data{{"password", "SCRV1:cGFzcw==:MTIzNDU2"}}));
    openvpn_import::removeStored(uuid);
    TEST_CHECK(vpn_notes::read(uuid) == vpn_notes::Notes{});
    while (andromeda::pendingFileText(openvpn_import::storedDirectory(uuid) / "notes.json").has_value()) {
      std::this_thread::yield();
    }
    std::filesystem::remove_all(home);
  }

  void testFailureKinds() {
    TEST_CHECK(!vpnFailureKind(2).has_value()); // the user ended it
    TEST_CHECK(vpnFailureKind(10) == VpnFailureKind::Rejected);
    TEST_CHECK(vpnFailureKind(6) == VpnFailureKind::NoAnswer);
    TEST_CHECK(vpnFailureKind(9) == VpnFailureKind::NoSecret);
    TEST_CHECK(vpnFailureKind(77) == VpnFailureKind::Other);
  }

} // namespace

TEST_MAIN(nm_vpn_secrets) {
  testHints();
  testDataWithoutHints();
  testWireguard();
  testVpnReply();
  testStaticCode();
  testFailureKinds();
  return 0;
}
