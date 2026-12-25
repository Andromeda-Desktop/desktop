#include "core/timer_manager.h"
#include "system/accessibility_text.h"
#include "tests/test_check.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <vector>

// A fake application on a private session bus, which also stands in for the accessibility bus: the text under a point
// comes from the right window and line, a password is never read, a slow or vanished app is given up, and nothing of
// the bus is used while large text is off.
namespace {
  using Reference = sdbus::Struct<std::string, sdbus::ObjectPath>;
  using Kind = PointedText::Kind;

  const sdbus::ServiceName kBus{"org.a11y.Bus"};
  const sdbus::ServiceName kRegistry{"org.a11y.atspi.Registry"};
  constexpr auto kAccessible = "org.a11y.atspi.Accessible";
  constexpr auto kComponent = "org.a11y.atspi.Component";
  constexpr auto kText = "org.a11y.atspi.Text";

  // The points of the window, by x.
  constexpr std::int32_t kParagraph = 1;
  constexpr std::int32_t kButton = 2;
  constexpr std::int32_t kPassword = 3;
  constexpr std::int32_t kSlow = 4;
  constexpr std::int32_t kNothing = 5;

  template <typename Ready>
  bool pumpUntil(sdbus::IConnection& session, AccessibilityBus& bus, Ready ready, bool timers = false) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      while (session.processPendingEvent()) {
      }
      bus.dispatch({}, 0);
      // The reader's deadline runs only where a test asks for it: a loaded machine must not end the other questions.
      if (timers) {
        TimerManager::instance().tick();
      }
      if (ready()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }

  struct Element {
    std::unique_ptr<sdbus::IObject> object;
    std::atomic<int> textAsked{0};
  };

  // One accessible object. `at` answers GetAccessibleAtPoint.
  template <typename At>
  void makeElement(
      sdbus::IConnection& app, Element& element, const char* path, std::uint32_t role, std::string name, bool showing,
      At at
  ) {
    element.object = sdbus::createObject(app, sdbus::ObjectPath{path});
    element.object
        ->addVTable(
            sdbus::registerProperty("Name").withGetter([name] { return name; }),
            sdbus::registerMethod("GetRole").implementedAs([role] { return role; }),
            sdbus::registerMethod("GetState").implementedAs([showing] {
              return std::vector<std::uint32_t>{showing ? 1U << 25U : 0U, 0U};
            }),
            sdbus::registerMethod("GetInterfaces").implementedAs([&element] {
              std::vector<std::string> interfaces{kAccessible, kComponent};
              // Only objects with text have the offset method registered below.
              if (element.object->getObjectPath() == "/text" || element.object->getObjectPath() == "/password") {
                interfaces.emplace_back(kText);
              }
              return interfaces;
            })
        )
        .forInterface(kAccessible);
    element.object->addVTable(sdbus::registerMethod("GetAccessibleAtPoint").implementedAs(std::move(at)))
        .forInterface(kComponent);
  }

  void addText(Element& element, std::int32_t offset, std::string line, std::int32_t start) {
    element.object
        ->addVTable(
            sdbus::registerMethod("GetOffsetAtPoint")
                .implementedAs([&element, offset](std::int32_t, std::int32_t, std::uint32_t) {
                  ++element.textAsked;
                  return offset;
                }),
            sdbus::registerMethod("GetStringAtOffset")
                .implementedAs([&element, offset, line, start](std::int32_t asked, std::uint32_t granularity) {
                  ++element.textAsked;
                  TEST_CHECK(asked == offset && granularity == 3);
                  return std::make_tuple(line, start, start + static_cast<std::int32_t>(line.size()));
                })
        )
        .forInterface(kText);
  }
} // namespace

int main() {
  std::atomic<bool> enabled{false};
  std::atomic<int> connections{0};
  std::atomic<int> queries{0};
  std::atomic<int> searches{0};
  std::atomic<bool> twin{false};
  std::atomic<bool> twinShowing{true};
  auto services = sdbus::createSessionBusConnection();
  auto app = sdbus::createSessionBusConnection();
  const std::string appName = app->getUniqueName();

  auto a11y = sdbus::createObject(*services, sdbus::ObjectPath{"/org/a11y/bus"});
  a11y->addVTable(
          sdbus::registerProperty("IsEnabled")
              .withGetter([&] { return enabled.load(); })
              .withSetter([&](const bool& value) { enabled = value; }),
          sdbus::registerProperty("ScreenReaderEnabled").withGetter([] { return false; })
  )
      .forInterface("org.a11y.Status");
  a11y->addVTable(sdbus::registerMethod("GetAddress").implementedAs([&] {
        ++connections;
        return std::string(std::getenv("DBUS_SESSION_BUS_ADDRESS"));
      }))
      .forInterface("org.a11y.Bus");

  auto registry = sdbus::createObject(*services, sdbus::ObjectPath{"/org/a11y/atspi/registry"});
  registry
      ->addVTable(sdbus::registerMethod("GetRegisteredEvents").implementedAs([&] {
        ++queries;
        return std::vector<sdbus::Struct<std::string, std::string>>{};
      }))
      .forInterface("org.a11y.atspi.Registry");
  auto desktop = sdbus::createObject(*services, sdbus::ObjectPath{"/org/a11y/atspi/accessible/root"});
  desktop
      ->addVTable(sdbus::registerMethod("GetChildren").implementedAs([&] {
        ++searches;
        return std::vector<Reference>{{appName, sdbus::ObjectPath{"/root"}}};
      }))
      .forInterface(kAccessible);

  const auto ref = [&appName](const char* path) { return Reference{appName, sdbus::ObjectPath{path}}; };
  const auto none = [ref](std::int32_t, std::int32_t, std::uint32_t) { return ref("/org/a11y/atspi/null"); };

  auto root = sdbus::createObject(*app, sdbus::ObjectPath{"/root"});
  root->addVTable(sdbus::registerMethod("GetChildren").implementedAs([&] {
          std::vector<Reference> windows{ref("/window")};
          if (twin) {
            windows.push_back(ref(twinShowing ? "/twin" : "/hidden"));
          }
          return windows;
        }))
      .forInterface(kAccessible);

  // The slow answer is held until the test lets it go.
  std::mutex heldMutex;
  std::optional<sdbus::Result<Reference>> held;
  std::atomic<int> holding{0};
  Element window;
  Element twinWindow;
  Element hiddenWindow;
  Element panel;
  Element text;
  Element button;
  Element password;
  makeElement(
      *app, window, "/window", 23, "Inbox", true,
      [&](sdbus::Result<Reference>&& result, std::int32_t x, std::int32_t, std::uint32_t coordinates) {
        TEST_CHECK(coordinates == 1);
        if (x == kSlow) {
          const std::scoped_lock lock(heldMutex);
          held.emplace(std::move(result));
          ++holding;
          return;
        }
        result.returnResults(ref(
            x == kParagraph    ? "/text"
                : x == kButton ? "/panel"
                : x == kPassword ? "/password"
                                 : "/org/a11y/atspi/null"
        ));
      }
  );
  makeElement(*app, twinWindow, "/twin", 23, "Inbox", true, none);
  makeElement(*app, hiddenWindow, "/hidden", 23, "Inbox", false, none);
  makeElement(*app, panel, "/panel", 39, "Toolbar", true, [ref](std::int32_t, std::int32_t, std::uint32_t) {
    return ref("/button");
  });
  makeElement(*app, button, "/button", 43, "Print", true, none);
  makeElement(*app, text, "/text", 73, "", true, none);
  addText(text, 15, "second line\n", 11);
  makeElement(*app, password, "/password", 40, "Password", true, none);
  addText(password, 0, "hunter2", 0);

  services->requestName(kRegistry);
  services->requestName(kBus);
  services->enterEventLoopAsync();
  app->enterEventLoopAsync();

  auto session = sdbus::createSessionBusConnection();
  AccessibilityBus bus;
  AccessibilityText reader(bus);
  const auto pid = static_cast<std::uint32_t>(::getpid());

  int answers = 0;
  PointedText last;
  const auto record = [&](const PointedText& found) {
    last = found;
    ++answers;
  };
  const auto ask = [&](std::int32_t x, const std::string& title = "Inbox") {
    const int before = answers;
    reader.ask(pid, title, x, 0, record);
    TEST_CHECK(pumpUntil(*session, bus, [&] { return answers > before; }));
    return last;
  };

  // Off: nothing of the bus is touched.
  TEST_CHECK(ask(kButton).kind == Kind::Unknown);
  TEST_CHECK(connections == 0 && searches == 0 && !enabled);

  reader.setEnabled(*session, true);
  TEST_CHECK(pumpUntil(*session, bus, [&] { return queries > 0; }));
  TEST_CHECK(enabled);

  TEST_CHECK((ask(kParagraph) == PointedText{Kind::Text, "second line"}));
  // No Text interface, two levels down: the control's name.
  TEST_CHECK((ask(kButton) == PointedText{Kind::Text, "Print"}));
  TEST_CHECK(ask(kPassword).kind == Kind::Secret);
  TEST_CHECK(password.textAsked == 0);
  // Nothing of the window at the point: its title is not an answer.
  TEST_CHECK(ask(kNothing).kind == Kind::Unknown);

  // A single window needs no matching title; another process has none.
  TEST_CHECK(ask(kButton, "Renamed").kind == Kind::Text);
  const int counted = answers;
  reader.ask(pid + 1, "Inbox", kButton, 0, record);
  TEST_CHECK(pumpUntil(*session, bus, [&] { return answers > counted; }));
  TEST_CHECK(last.kind == Kind::Unknown);

  // Two shown windows of one name cannot be told apart; a hidden one does not count.
  twin = true;
  TEST_CHECK(ask(kButton).kind == Kind::Unknown);
  twinShowing = false;
  TEST_CHECK((ask(kButton) == PointedText{Kind::Text, "Print"}));
  twin = false;

  // A new question replaces the one in flight, which is never answered.
  int stale = 0;
  reader.ask(pid, "Inbox", kSlow, 0, [&](const PointedText&) { ++stale; });
  TEST_CHECK(pumpUntil(*session, bus, [&] { return holding == 1; }));
  TEST_CHECK(ask(kButton).text == "Print");
  TEST_CHECK(stale == 0);

  // A slow app is given up at the deadline, and its late reply shows nothing.
  const auto asked = std::chrono::steady_clock::now();
  const int before = answers;
  reader.ask(pid, "Inbox", kSlow, 0, record);
  TEST_CHECK(pumpUntil(*session, bus, [&] { return answers > before; }, true));
  TEST_CHECK(last.kind == Kind::Unknown);
  TEST_CHECK(std::chrono::steady_clock::now() - asked >= AccessibilityText::kDeadline);
  TEST_CHECK(pumpUntil(*session, bus, [&] { return holding == 2; }));
  {
    const std::scoped_lock lock(heldMutex);
    held->returnResults(ref("/text"));
    held.reset();
  }
  TEST_CHECK(ask(kButton).text == "Print");
  TEST_CHECK(answers == before + 2);

  // The app is gone.
  app->leaveEventLoop();
  root.reset();
  for (Element* element : {&window, &twinWindow, &hiddenWindow, &panel, &text, &button, &password}) {
    element->object.reset();
  }
  app.reset();
  TEST_CHECK(ask(kButton).kind == Kind::Unknown);

  // Off again: accessibility is turned off and nothing is asked.
  reader.setEnabled(*session, false);
  TEST_CHECK(pumpUntil(*session, bus, [&] { return !enabled; }));
  const int searched = searches;
  TEST_CHECK(ask(kButton).kind == Kind::Unknown);
  TEST_CHECK(searches == searched);

  services->leaveEventLoop();
  return 0;
}
