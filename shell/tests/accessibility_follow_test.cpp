#include "desktop-unstable-v1-client-protocol.h"
#include "system/accessibility_follow.h"
#include "tests/test_check.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

// On a private session bus, which also stands in for the accessibility bus: following starts when that bus appears
// late, and again after the bus or its registry restarts; only the active app is followed, and accessibility goes off
// again unless someone else listens.
namespace {
  const sdbus::ServiceName kBus{"org.a11y.Bus"};
  const sdbus::ServiceName kRegistry{"org.a11y.atspi.Registry"};
  const sdbus::ObjectPath kWidget{"/test/widget"};
  // The events one connection asks the registry for.
  constexpr int kEvents = 4;

  using Rect = std::array<std::int32_t, 4>;
  constexpr Rect kFirstRect{10, 20, 30, 40};
  constexpr Rect kSecondRect{50, 60, 70, 80};

  template <typename Ready> bool pumpUntil(sdbus::IConnection& session, AccessibilityBus& bus, Ready ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      while (session.processPendingEvent()) {
      }
      bus.dispatch({}, 0);
      if (ready()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }

  std::unique_ptr<sdbus::IObject> makeWidget(sdbus::IConnection& app, const Rect& rect, std::atomic<int>& asked) {
    auto widget = sdbus::createObject(app, kWidget);
    widget
        ->addVTable(sdbus::registerMethod("GetExtents").implementedAs([rect, &asked](std::uint32_t) {
          ++asked;
          return sdbus::Struct<std::int32_t, std::int32_t, std::int32_t, std::int32_t>{
              rect[0], rect[1], rect[2], rect[3]
          };
        }))
        .forInterface("org.a11y.atspi.Component");
    return widget;
  }

  void focus(sdbus::IObject& widget) {
    widget.emitSignal("StateChanged")
        .onInterface("org.a11y.atspi.Event.Object")
        .withArguments(std::string("focused"), std::int32_t{1});
  }

  void activate(sdbus::IObject& widget) { widget.emitSignal("Activate").onInterface("org.a11y.atspi.Event.Window"); }
} // namespace

int main() {
  std::atomic<int> registered{0};
  std::atomic<int> queries{0};
  std::atomic<bool> enabled{false};
  std::atomic<bool> screenReader{false};
  std::atomic<int> firstAsked{0};
  std::atomic<int> secondAsked{0};
  auto services = sdbus::createSessionBusConnection();
  // Another application.
  auto second = sdbus::createSessionBusConnection();

  auto bus = sdbus::createObject(*services, sdbus::ObjectPath{"/org/a11y/bus"});
  bus->addVTable(
         sdbus::registerProperty("IsEnabled")
             .withGetter([&] { return enabled.load(); })
             .withSetter([&](const bool& value) { enabled = value; }),
         sdbus::registerProperty("ScreenReaderEnabled").withGetter([] { return false; })
  )
      .forInterface("org.a11y.Status");
  bus->addVTable(sdbus::registerMethod("GetAddress").implementedAs([] {
       return std::string(std::getenv("DBUS_SESSION_BUS_ADDRESS"));
     }))
      .forInterface("org.a11y.Bus");

  auto registry = sdbus::createObject(*services, sdbus::ObjectPath{"/org/a11y/atspi/registry"});
  registry
      ->addVTable(
          sdbus::registerMethod("RegisterEvent").implementedAs([&](const std::string&) { ++registered; }),
          sdbus::registerMethod("GetRegisteredEvents").implementedAs([&] {
            ++queries;
            const std::string caller = registry->getCurrentlyProcessedMessage().getSender();
            std::vector<sdbus::Struct<std::string, std::string>> events{{caller, "window:activate"}};
            if (screenReader) {
              events.push_back({":0.0", "object:state-changed:focused"});
            }
            return events;
          })
      )
      .forInterface("org.a11y.atspi.Registry");

  auto widget = makeWidget(*services, kFirstRect, firstAsked);
  auto secondWidget = makeWidget(*second, kSecondRect, secondAsked);
  services->requestName(kRegistry);
  services->enterEventLoopAsync();
  second->enterEventLoopAsync();

  auto session = sdbus::createSessionBusConnection();
  int reports = 0;
  Rect last{};
  AccessibilityBus accessibility;
  AccessibilityFollow follow(accessibility, [&](std::uint32_t source, std::int32_t x, std::int32_t y,
                                                std::int32_t width, std::int32_t height) {
    TEST_CHECK(source == DSK_SHELL_V1_ZOOM_SOURCE_FOCUS);
    last = {x, y, width, height};
    ++reports;
  });
  // Waits for the report of a focus sent now, so every reply the follower got before it is in.
  const auto focusReported = [&] {
    const int before = reports;
    focus(*widget);
    return pumpUntil(*session, accessibility, [&] { return reports > before; }) && last == kFirstRect;
  };
  // Returns once the second app has handled, and its signals have passed, everything sent to it before.
  const auto pingSecond = [&] {
    sdbus::createProxy(*session, sdbus::ServiceName{second->getUniqueName()}, kWidget)
        ->callMethod("Ping")
        .onInterface("org.freedesktop.DBus.Peer");
  };
  const auto registeredAgain = [&](int seen) {
    return pumpUntil(*session, accessibility, [&] { return registered >= seen + kEvents; });
  };

  // Zoom starts before the accessibility bus is there.
  follow.setSources(*session, DSK_SHELL_V1_ZOOM_SOURCE_FOCUS);
  services->requestName(kBus);
  TEST_CHECK(registeredAgain(0));
  TEST_CHECK(enabled);
  TEST_CHECK(focusReported());

  // The second app's focus counts only once its window is activated.
  activate(*widget);
  focus(*secondWidget);
  pingSecond();
  TEST_CHECK(focusReported());
  pingSecond();
  TEST_CHECK(secondAsked == 0);
  activate(*secondWidget);
  TEST_CHECK(pumpUntil(*session, accessibility, [&] { return last == kSecondRect; }));

  // The bus restarts.
  int seen = registered;
  services->releaseName(kBus);
  services->requestName(kBus);
  TEST_CHECK(registeredAgain(seen));
  TEST_CHECK(focusReported());

  // The registry alone restarts and has forgotten who listens.
  seen = registered;
  services->releaseName(kRegistry);
  services->requestName(kRegistry);
  TEST_CHECK(registeredAgain(seen));

  // Nobody else listens: stopping turns accessibility off again.
  TEST_CHECK(focusReported());
  follow.setSources(*session, 0);
  TEST_CHECK(pumpUntil(*session, accessibility, [&] { return !enabled; }));

  // Holding it turns it on without anyone following, and letting go turns it off.
  AccessibilityHold hold(accessibility);
  hold.hold(*session);
  TEST_CHECK(pumpUntil(*session, accessibility, [&] { return enabled.load(); }));
  hold.release();
  TEST_CHECK(pumpUntil(*session, accessibility, [&] { return !enabled; }));

  // A screen reader that starts later keeps it on.
  seen = registered;
  follow.setSources(*session, DSK_SHELL_V1_ZOOM_SOURCE_FOCUS);
  TEST_CHECK(registeredAgain(seen));
  TEST_CHECK(enabled);
  TEST_CHECK(focusReported());
  screenReader = true;
  const int asked = queries;
  registry->emitSignal("EventListenerRegistered").onInterface("org.a11y.atspi.Registry");
  TEST_CHECK(pumpUntil(*session, accessibility, [&] { return queries > asked; }));
  TEST_CHECK(focusReported());
  follow.setSources(*session, 0);
  // Read over the connection that would have written it, so a write arrives first.
  const bool stillOn = sdbus::createProxy(*session, kBus, sdbus::ObjectPath{"/org/a11y/bus"})
                           ->getProperty("IsEnabled")
                           .onInterface("org.a11y.Status")
                           .get<bool>();
  TEST_CHECK(stillOn);

  second->leaveEventLoop();
  services->leaveEventLoop();
  return 0;
}
