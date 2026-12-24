#include "desktop-unstable-v1-client-protocol.h"
#include "system/accessibility_follow.h"
#include "tests/test_check.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>

// On a private session bus, which also stands in for the accessibility bus: following starts when that bus appears
// late, and again after the bus or its registry restarts.
namespace {
  const sdbus::ServiceName kBus{"org.a11y.Bus"};
  const sdbus::ServiceName kRegistry{"org.a11y.atspi.Registry"};
  // The events one connection asks the registry for.
  constexpr int kEvents = 4;

  template <typename Ready> bool pumpUntil(sdbus::IConnection& session, AccessibilityFollow& follow, Ready ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      while (session.processPendingEvent()) {
      }
      follow.dispatch({}, 0);
      if (ready()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }
} // namespace

int main() {
  std::atomic<int> registered{0};
  auto services = sdbus::createSessionBusConnection();

  auto bus = sdbus::createObject(*services, sdbus::ObjectPath{"/org/a11y/bus"});
  bus->addVTable(
         sdbus::registerProperty("IsEnabled").withGetter([] { return true; }),
         sdbus::registerProperty("ScreenReaderEnabled").withGetter([] { return false; })
  )
      .forInterface("org.a11y.Status");
  bus->addVTable(sdbus::registerMethod("GetAddress").implementedAs([] {
       return std::string(std::getenv("DBUS_SESSION_BUS_ADDRESS"));
     }))
      .forInterface("org.a11y.Bus");

  auto registry = sdbus::createObject(*services, sdbus::ObjectPath{"/org/a11y/atspi/registry"});
  registry
      ->addVTable(sdbus::registerMethod("RegisterEvent").implementedAs([&](const std::string&) { ++registered; }))
      .forInterface("org.a11y.atspi.Registry");

  auto widget = sdbus::createObject(*services, sdbus::ObjectPath{"/test/widget"});
  widget
      ->addVTable(sdbus::registerMethod("GetExtents").implementedAs([](std::uint32_t) {
        return sdbus::Struct<std::int32_t, std::int32_t, std::int32_t, std::int32_t>{10, 20, 30, 40};
      }))
      .forInterface("org.a11y.atspi.Component");
  services->requestName(kRegistry);
  services->enterEventLoopAsync();

  auto session = sdbus::createSessionBusConnection();
  int reports = 0;
  AccessibilityFollow follow([&](std::uint32_t source, std::int32_t x, std::int32_t y, std::int32_t width,
                                 std::int32_t height) {
    TEST_CHECK(source == DSK_SHELL_V1_ZOOM_SOURCE_FOCUS);
    TEST_CHECK(x == 10 && y == 20 && width == 30 && height == 40);
    ++reports;
  });
  const auto focus = [&] {
    widget->emitSignal("StateChanged")
        .onInterface("org.a11y.atspi.Event.Object")
        .withArguments(std::string("focused"), std::int32_t{1});
  };

  // Zoom starts before the accessibility bus is there.
  follow.setSources(*session, DSK_SHELL_V1_ZOOM_SOURCE_FOCUS);
  services->requestName(kBus);
  TEST_CHECK(pumpUntil(*session, follow, [&] { return registered >= kEvents; }));
  focus();
  TEST_CHECK(pumpUntil(*session, follow, [&] { return reports == 1; }));

  // The bus restarts.
  int seen = registered;
  services->releaseName(kBus);
  services->requestName(kBus);
  TEST_CHECK(pumpUntil(*session, follow, [&] { return registered >= seen + kEvents; }));
  focus();
  TEST_CHECK(pumpUntil(*session, follow, [&] { return reports == 2; }));

  // The registry alone restarts and has forgotten who listens.
  seen = registered;
  services->releaseName(kRegistry);
  services->requestName(kRegistry);
  TEST_CHECK(pumpUntil(*session, follow, [&] { return registered >= seen + kEvents; }));

  follow.setSources(*session, 0);
  services->leaveEventLoop();
  return 0;
}
