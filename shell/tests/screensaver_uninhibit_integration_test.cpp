// org.freedesktop.ScreenSaver: only the client that inhibited can end its inhibit; a cookie another client names, one
// kept from before the shell restarted for example, changes nothing.
#include "dbus/idle/screensaver_service.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>

using namespace std::chrono_literals;

namespace {

  struct Client {
    std::unique_ptr<sdbus::IConnection> bus = sdbus::createSessionBusConnection();
    std::unique_ptr<sdbus::IProxy> proxy = sdbus::createProxy(
        *bus, sdbus::ServiceName{"org.freedesktop.ScreenSaver"}, sdbus::ObjectPath{"/org/freedesktop/ScreenSaver"}
    );
  };

} // namespace

int main() {
  ScreenSaverService service(nullptr);
  TEST_CHECK(service.hasScreenSaverBus());
  Client player;
  Client other;
  const auto pump = [&](auto ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      service.processPendingEvents();
      for (const Client* client : {&player, &other}) {
        while (client->bus->processPendingEvent()) {
        }
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(ready());
  };

  std::uint32_t cookie = 0;
  player.proxy->callMethodAsync("Inhibit")
      .onInterface("org.freedesktop.ScreenSaver")
      .withArguments(std::string("Player"), std::string("a film"))
      .uponReplyInvoke([&](std::optional<sdbus::Error> error, std::uint32_t given) {
        TEST_CHECK(!error.has_value());
        cookie = given;
      });
  pump([&] { return cookie != 0; });
  TEST_CHECK(service.inhibitLocks() == 1);

  const auto uninhibit = [&](Client& client) {
    bool answered = false;
    client.proxy->callMethodAsync("UnInhibit")
        .onInterface("org.freedesktop.ScreenSaver")
        .withArguments(cookie)
        .uponReplyInvoke([&](std::optional<sdbus::Error> error) {
          TEST_CHECK(!error.has_value());
          answered = true;
        });
    pump([&] { return answered; });
  };
  uninhibit(other);
  TEST_CHECK(service.inhibitLocks() == 1);
  uninhibit(player);
  TEST_CHECK(service.inhibitLocks() == 0);
  return 0;
}
