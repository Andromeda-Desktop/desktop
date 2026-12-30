#include "dbus/network/vpn_keeper.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace {

  using namespace std::chrono_literals;

  struct Log {
    std::vector<std::string> connected;
    std::vector<std::string> dropped;
    std::vector<VpnFailureKind> gaveUp;
  };

  VpnKeeper::Hooks hooks(Log& log) {
    return {
        .connect = [&log](const std::string& path) { log.connected.push_back(path); },
        .dropped = [&log](const std::string& path) { log.dropped.push_back(path); },
        .gaveUp = [&log](const std::string&, VpnFailureKind kind) { log.gaveUp.push_back(kind); },
    };
  }

  void run(std::chrono::milliseconds time) {
    const auto end = std::chrono::steady_clock::now() + time;
    while (std::chrono::steady_clock::now() < end) {
      std::this_thread::sleep_for(10ms);
      TimerManager::instance().tick();
    }
  }

  const VpnKeeper::Link kHome{.online = true, .id = "home"};
  const VpnKeeper::Link kCafe{.online = true, .id = "cafe", .openWifi = true};

  // One that drops while online is said once and tried again; each network change brings it back too.
  void testDrop() {
    Log log;
    VpnKeeper keeper(hooks(log));
    keeper.setRules({{"/a", VpnTurnOn::Never}});
    keeper.setLink(kHome);
    keeper.cameUp("/a");
    keeper.ended("/a");
    TEST_CHECK(log.dropped.empty() && keeper.dropped("/a"));
    run(2100ms);
    TEST_CHECK(log.dropped.size() == 1 && log.connected.size() == 1);
    TEST_CHECK(keeper.failed("/a", VpnFailureKind::NoAnswer));
    TEST_CHECK(log.gaveUp.empty());
    keeper.setLink(kCafe);
    run(1600ms);
    TEST_CHECK(log.connected.size() == 2 && log.dropped.size() == 1);
    TEST_CHECK(keeper.failed("/a", VpnFailureKind::Rejected));
    TEST_CHECK(log.gaveUp.size() == 1 && keeper.dropped("/a"));
    keeper.setLink(kHome);
    TEST_CHECK(!keeper.dropped("/a"));
  }

  // Asleep or out of Wi-Fi: nothing is said, and it comes back with the network.
  void testOffline() {
    Log log;
    VpnKeeper keeper(hooks(log));
    keeper.setRules({{"/a", VpnTurnOn::Never}});
    keeper.setLink(kHome);
    keeper.cameUp("/a");
    keeper.ended("/a");
    keeper.setLink({});
    run(2100ms);
    TEST_CHECK(log.connected.empty());
    keeper.setLink(kHome);
    run(1600ms);
    TEST_CHECK(log.connected.size() == 1 && log.dropped.empty());
  }

  void testRules() {
    Log log;
    VpnKeeper keeper(hooks(log));
    keeper.setRules({{"/open", VpnTurnOn::OpenWifi}, {"/never", VpnTurnOn::Never}});
    keeper.setLink(kHome);
    run(1600ms);
    TEST_CHECK(log.connected.empty());
    keeper.setLink(kCafe);
    run(1600ms);
    TEST_CHECK(log.connected == std::vector<std::string>{"/open"});
    keeper.cameUp("/open");
    // Turned off by hand: not again on this network.
    keeper.userOff("/open");
    keeper.ended("/open");
    keeper.setRules({{"/open", VpnTurnOn::Always}, {"/never", VpnTurnOn::Never}});
    run(1600ms);
    TEST_CHECK(log.connected.size() == 1);
    keeper.setLink(kHome);
    run(1600ms);
    TEST_CHECK(log.connected.size() == 2);
    // Removed while it is tried.
    keeper.setRules({});
    TEST_CHECK(!keeper.failed("/open", VpnFailureKind::NoAnswer));
  }

  // The user's own connect fails: the keeper stays out of it.
  void testNotOurs() {
    Log log;
    VpnKeeper keeper(hooks(log));
    keeper.setRules({{"/a", VpnTurnOn::Never}});
    keeper.setLink(kHome);
    keeper.userOn("/a");
    TEST_CHECK(!keeper.failed("/a", VpnFailureKind::NoAnswer));
    run(2100ms);
    TEST_CHECK(log.connected.empty() && log.gaveUp.empty());
  }

  // After a restart of NetworkManager a path can name another profile: a waiting try does not reach it.
  void testRestart() {
    Log log;
    VpnKeeper keeper(hooks(log));
    keeper.setRules({{"/a", VpnTurnOn::Never}});
    keeper.setLink(kHome);
    keeper.cameUp("/a");
    keeper.ended("/a");
    keeper.forgetAll();
    keeper.setRules({{"/a", VpnTurnOn::Never}});
    keeper.setLink(kHome);
    run(2100ms);
    TEST_CHECK(log.connected.empty() && log.dropped.empty() && !keeper.dropped("/a"));
  }

} // namespace

TEST_MAIN(vpn_keeper) {
  testDrop();
  testOffline();
  testRules();
  testNotOurs();
  testRestart();
  return 0;
}
