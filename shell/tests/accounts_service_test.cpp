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

  int serve(const std::filesystem::path& started) {
    std::ofstream(started) << "started\n";
    const sdbus::InterfaceName user{"org.freedesktop.Accounts.User"};
    const sdbus::ObjectPath path{"/org/freedesktop/Accounts/User1"};
    std::string name = "Before";
    std::string icon;
    auto bus = sdbus::createSessionBusConnection();
    auto accounts = sdbus::createObject(*bus, sdbus::ObjectPath{"/org/freedesktop/Accounts"});
    auto account = sdbus::createObject(*bus, path);
    accounts->addVTable(sdbus::registerMethod("FindUserById").implementedAs([&](std::int64_t) { return path; }))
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
    bus->enterEventLoop();
    return 0;
  }

} // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::string_view(argv[1]) == "serve") {
    return serve(argv[2]);
  }
  TEST_CHECK(argc == 2);
  const std::filesystem::path started = argv[1];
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

  {
    AccountsService accounts(bus);
    TEST_CHECK(accounts.iconFile() == home + "/.face");
    // The watch's own question is answered before this later one, so a start it caused would show.
    bool answered = false;
    auto probe = sdbus::createProxy(
        bus.connection(), sdbus::ServiceName{"org.freedesktop.DBus"}, sdbus::ObjectPath{"/org/freedesktop/DBus"}
    );
    probe->callMethodAsync("GetId").onInterface("org.freedesktop.DBus").uponReplyInvoke(
        [&](std::optional<sdbus::Error>, const std::string&) { answered = true; }
    );
    TEST_CHECK(pump([&] { return answered; }));
    TEST_CHECK(!std::filesystem::exists(started));

    // Two changes at once, before the daemon runs: both arrive.
    std::optional<std::string> renamed;
    accounts.setRealName("After", [&](std::string error) { renamed = std::move(error); });
    TEST_CHECK(accounts.setIconFile("/new/picture"));
    TEST_CHECK(pump([&] { return renamed && accounts.realName() == "After" && accounts.iconFile() == "/new/picture"; }));
    TEST_CHECK(renamed->empty() && std::filesystem::exists(started));
  }

  // A daemon that already runs is asked.
  AccountsService later(bus);
  TEST_CHECK(pump([&] { return later.realName() == "After" && later.iconFile() == "/new/picture"; }));
  std::println("PASS accounts service");
  return 0;
}
