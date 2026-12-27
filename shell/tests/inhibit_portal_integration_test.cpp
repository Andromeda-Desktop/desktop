// The Inhibit portal when xdg-desktop-portal leaves the bus: its requests end, so idle and sleep are not blocked for
// ever by an app that nobody can speak for any more.
#include "dbus/logind/logind_service.h"
#include "dbus/portal/inhibit_portal.h"
#include "dbus/session_bus.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <map>
#include <memory>
#include <poll.h>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

int main() {
  const auto* system = std::getenv("DBUS_SYSTEM_BUS_ADDRESS");
  const auto* session = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  TEST_CHECK(system && session && std::string_view(system) == session);

  // logind: a block lasts until its fd is closed everywhere, which its pipe tells.
  auto logindBus = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.freedesktop.login1"});
  auto logindObject = sdbus::createObject(*logindBus, sdbus::ObjectPath{"/org/freedesktop/login1"});
  std::vector<std::pair<std::string, int>> blocks;
  logindObject
      ->addVTable(
          sdbus::registerMethod("Inhibit").implementedAs(
              [&](const std::string& what, const std::string&, const std::string&, const std::string&) {
                int ends[2];
                TEST_CHECK(::pipe2(ends, O_CLOEXEC) == 0);
                blocks.emplace_back(what, ends[0]);
                return sdbus::UnixFd{ends[1], sdbus::adopt_fd};
              }
          )
      )
      .forInterface("org.freedesktop.login1.Manager");
  const auto held = [&] {
    std::string out;
    for (const auto& [what, fd] : blocks) {
      pollfd state{.fd = fd, .events = POLLIN, .revents = 0};
      ::poll(&state, 1, 0);
      if ((state.revents & POLLHUP) == 0) {
        out += what + " ";
      }
    }
    return out;
  };

  SystemBus systemBus;
  SessionBus sessionBus{sdbus::ServiceName{"org.freedesktop.impl.portal.desktop.andromeda.shell"}};
  LogindService logind(systemBus);
  InhibitPortal portal(sessionBus, &logind);
  int changes = 0;
  int answers = 0;
  portal.setChangeCallback([&] { ++changes; });
  portal.setAnsweredCallback([&] { ++answers; });

  const sdbus::ServiceName frontendName{"org.freedesktop.portal.Desktop"};
  std::unique_ptr<sdbus::IConnection> frontend;
  std::unique_ptr<sdbus::IProxy> proxy;
  // Every call is asynchronous: both ends run on this thread.
  const auto pump = [&](const std::function<bool()>& ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      systemBus.processPendingEvents();
      sessionBus.processPendingEvents();
      while (logindBus->processPendingEvent()) {
      }
      while (frontend != nullptr && frontend->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(ready());
  };
  const auto startFrontend = [&] {
    frontend = sdbus::createSessionBusConnection(frontendName);
    proxy = sdbus::createProxy(
        *frontend, sdbus::ServiceName{"org.freedesktop.impl.portal.desktop.andromeda.shell"},
        sdbus::ObjectPath{"/org/freedesktop/portal/desktop"}
    );
  };
  const auto inhibit = [&](const std::string& handle, std::uint32_t flags) {
    proxy->callMethodAsync("Inhibit")
        .onInterface("org.freedesktop.impl.portal.Inhibit")
        .withArguments(
            sdbus::ObjectPath{handle}, std::string{"e2e.app"}, std::string{}, flags,
            std::map<std::string, sdbus::Variant>{}
        )
        .uponReplyInvoke([](std::optional<sdbus::Error> error) { TEST_CHECK(!error.has_value()); });
  };
  constexpr std::uint32_t kLogout = 1;
  constexpr std::uint32_t kSuspend = 4;
  constexpr std::uint32_t kIdle = 8;

  startFrontend();
  inhibit("/org/freedesktop/portal/desktop/request/1_1/a", kIdle | kSuspend | kLogout);
  bool monitored = false;
  proxy->callMethodAsync("CreateMonitor")
      .onInterface("org.freedesktop.impl.portal.Inhibit")
      .withArguments(
          sdbus::ObjectPath{"/org/freedesktop/portal/desktop/request/1_1/m"},
          sdbus::ObjectPath{"/org/freedesktop/portal/desktop/session/1_1/m"}, std::string{"e2e.app"}, std::string{}
      )
      .uponReplyInvoke([&](std::optional<sdbus::Error> error, std::uint32_t response) {
        monitored = !error.has_value() && response == 0;
      });
  pump([&] { return held() == "idle sleep " && monitored; });
  TEST_CHECK(portal.idleInhibitorCount() == 1 && portal.sleepInhibitorAppIds().size() == 1);
  TEST_CHECK(portal.logoutInhibitors().size() == 1 && changes == 1);
  portal.setSessionState(InhibitPortal::SessionState::QueryEnd);
  TEST_CHECK(portal.awaitingAnswers());

  // The frontend goes: both blocks are released, and the session end no longer waits for its monitor.
  proxy.reset();
  frontend.reset();
  pump([&] { return held().empty(); });
  TEST_CHECK(portal.idleInhibitorCount() == 0 && portal.sleepInhibitorAppIds().empty());
  TEST_CHECK(portal.logoutInhibitors().empty());
  TEST_CHECK(!portal.awaitingAnswers() && changes == 2 && answers == 1);

  // The next one starts with nothing and its own requests hold.
  startFrontend();
  inhibit("/org/freedesktop/portal/desktop/request/1_1/a", kIdle);
  pump([&] { return held() == "idle "; });
  TEST_CHECK(portal.idleInhibitorCount() == 1 && changes == 3);
}
