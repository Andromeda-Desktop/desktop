// The accessibility bus ends while a screen reader runs, and its launcher gives the address of a new one: the app's tree
// is published there again. Runs on a private session bus (dbus-run-session) with a stand-in org.a11y.Bus.

#include "a11y/atspi_bridge.h"
#include "core/timer_manager.h"

#include <array>
#include <chrono>
#include <csignal>
#include <functional>
#include <map>
#include <poll.h>
#include <print>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {
  // A bus of its own, as at-spi-bus-launcher starts one.
  struct Bus {
    pid_t pid = -1;
    std::string address;

    void start() {
      std::array<int, 2> out{};
      if (::pipe(out.data()) != 0) {
        return;
      }
      pid = ::fork();
      if (pid == 0) {
        ::dup2(out[1], STDOUT_FILENO);
        ::execlp("dbus-daemon", "dbus-daemon", "--session", "--nofork", "--print-address=1", nullptr);
        ::_exit(127);
      }
      ::close(out[1]);
      address.clear();
      for (char c = 0; ::read(out[0], &c, 1) == 1 && c != '\n';) {
        address += c;
      }
      ::close(out[0]);
    }
    void end() {
      if (pid > 0) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, nullptr, 0);
        pid = -1;
      }
    }
  };
} // namespace

int main() {
  Bus bus;
  bus.start();
  if (bus.address.empty()) {
    std::println(stderr, "a11y_bus_restart_test: no dbus-daemon");
    return 77;
  }

  auto launcher = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.a11y.Bus"});
  auto object = sdbus::createObject(*launcher, sdbus::ObjectPath{"/org/a11y/bus"});
  int asked = 0;
  object
      ->addVTable(sdbus::registerMethod("GetAddress").implementedAs([&] {
        ++asked;
        return bus.address;
      }))
      .forInterface("org.a11y.Bus");
  object
      ->addVTable(
          sdbus::registerProperty("IsEnabled").withGetter([] { return true; }),
          sdbus::registerProperty("ScreenReaderEnabled").withGetter([] { return true; })
      )
      .forInterface("org.a11y.Status");

  auto session = sdbus::createSessionBusConnection();
  AtspiBridge bridge;
  const auto pump = [&](const std::function<bool()>& done) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done() && std::chrono::steady_clock::now() < end) {
      while (launcher->processPendingEvent() || session->processPendingEvent()) {
      }
      bridge.dispatch();
      TimerManager::instance().tick();
      ::poll(nullptr, 0, 5);
    }
    return done();
  };

  int failures = 0;
  const auto expect = [&failures](bool ok, const char* message) {
    if (!ok) {
      std::println(stderr, "a11y_bus_restart_test: {}", message);
      ++failures;
    }
  };
  bridge.start(*session, "test");
  expect(pump([&] { return bridge.active(); }), "the app did not reach the accessibility bus");
  const int before = asked;
  bus.end();
  bus.start();
  expect(pump([&] { return asked > before && bridge.active(); }), "the app stayed away from the new accessibility bus");
  bridge.stop();
  bus.end();
  return failures == 0 ? 0 : 1;
}
