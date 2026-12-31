// AccountsService against a stand-in accounts-daemon that the private bus starts on demand (accounts_service.sh): the
// name and picture come without it, a change starts it, and what it then says is followed.
#include "dbus/accounts/accounts_service.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <print>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;

namespace {

  // Writes the user of every lookup to `asked`.
  int serve(const std::filesystem::path& asked) {
    const sdbus::InterfaceName user{"org.freedesktop.Accounts.User"};
    const sdbus::ObjectPath path{"/org/freedesktop/Accounts/User1"};
    std::string name = "Before";
    std::string icon;
    auto bus = sdbus::createSessionBusConnection();
    auto accounts = sdbus::createObject(*bus, sdbus::ObjectPath{"/org/freedesktop/Accounts"});
    auto account = sdbus::createObject(*bus, path);
    accounts->addVTable(sdbus::registerMethod("FindUserById").implementedAs([&](std::int64_t uid) {
      std::ofstream(asked, std::ios::app) << uid << '\n';
      return path;
    }))
        .forInterface("org.freedesktop.Accounts");
    account
        ->addVTable(
            sdbus::registerProperty("Uid").withGetter([] { return static_cast<std::uint64_t>(getuid()); }),
            sdbus::registerProperty("RealName").withGetter([&] { return name; }),
            sdbus::registerProperty("IconFile").withGetter([&] { return icon; }),
            sdbus::registerMethod("SetRealName").implementedAs([&](const std::string& next) {
              name = next;
              account->emitPropertiesChangedSignal(user, {sdbus::PropertyName{"RealName"}});
            }),
            sdbus::registerMethod("SetIconFile").implementedAs([&](const std::string& next) { icon = next; })
        )
        .forInterface(user);
    bus->requestName(sdbus::ServiceName{"org.freedesktop.Accounts"});
    try {
      bus->enterEventLoop();
    } catch (const sdbus::Error&) {
      // The private bus ended, and the test with it.
    }
    return 0;
  }

} // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::string_view(argv[1]) == "serve") {
    return serve(argv[2]);
  }
  TEST_CHECK(argc == 3);
  const std::string_view part = argv[1];
  const std::filesystem::path asked = argv[2];
  const std::string home = std::getenv("HOME");
  SystemBus bus;
  const auto pump = [&](auto ready) {
    const auto end = std::chrono::steady_clock::now() + 10s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      std::this_thread::sleep_for(1ms);
    }
    return ready();
  };

  if (part == "idle") {
    AccountsService accounts(bus);
    TEST_CHECK(accounts.iconFile() == home + "/.face");
    // The bus keeps the calls in order, so the daemon would hear one of the service's own before this one.
    bool answered = false;
    auto daemon = sdbus::createProxy(
        bus.connection(), sdbus::ServiceName{"org.freedesktop.Accounts"}, sdbus::ObjectPath{"/org/freedesktop/Accounts"}
    );
    daemon->callMethodAsync("FindUserById")
        .onInterface("org.freedesktop.Accounts")
        .withArguments(std::int64_t{-1})
        .uponReplyInvoke([&](std::optional<sdbus::Error> error, const sdbus::ObjectPath&) { answered = !error; });
    TEST_CHECK(pump([&] { return answered; }));
    std::string first;
    std::getline(std::ifstream(asked) >> std::ws, first);
    TEST_CHECK(first == "-1");
    std::println("PASS the name and picture do not start accounts-daemon");
    return 0;
  }

  {
    AccountsService accounts(bus);
    // Two changes at once, before the daemon runs: both arrive.
    std::optional<std::string> renamed;
    accounts.setRealName("After", [&](std::string error) { renamed = std::move(error); });
    TEST_CHECK(accounts.setIconFile("/new/picture"));
    TEST_CHECK(pump([&] { return renamed && accounts.realName() == "After" && accounts.iconFile() == "/new/picture"; }));
    TEST_CHECK(renamed->empty());
  }

  // A daemon that already runs is asked.
  AccountsService later(bus);
  TEST_CHECK(pump([&] { return later.realName() == "After" && later.iconFile() == "/new/picture"; }));
  std::println("PASS a change starts it, and a running one is asked");
  return 0;
}
