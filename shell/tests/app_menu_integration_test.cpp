#include "dbus/appmenu/app_menu_registrar.h"
#include "dbus/session_bus.h"
#include "shell/bar/widgets/dbus_menu_client.h"
#include "tests/test_check.h"

#include <chrono>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <thread>

namespace {
  using Layout = sdbus::Struct<std::int32_t, std::map<std::string, sdbus::Variant>, std::vector<sdbus::Variant>>;

  template <typename Predicate> void waitFor(SessionBus& shell, Predicate ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!ready() && std::chrono::steady_clock::now() < deadline) {
      shell.processPendingEvents();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    TEST_CHECK(ready());
  }
} // namespace

int main() {
  SessionBus shell;
  AppMenuRegistrar registrar(shell);
  {
    auto app = sdbus::createSessionBusConnection();
    const auto sender = app->getUniqueName();
    auto proxy = sdbus::createProxy(*app, sdbus::ServiceName{"com.canonical.AppMenu.Registrar"},
                                   sdbus::ObjectPath{"/com/canonical/AppMenu/Registrar"});
    auto menu = sdbus::createObject(*app, sdbus::ObjectPath{"/MenuBar/3"});
    int attempts = 0;
    bool prepared = false;
    menu->addVTable(
        sdbus::registerMethod("GetLayout").implementedAs(
            [&](std::int32_t id, std::int32_t depth, std::vector<std::string>) {
              TEST_CHECK(depth == 1);
              if (attempts++ == 0) {
                throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.DBus.Error.NoReply"}, "delayed");
              }
              Layout layout{id, {}, {}};
              if (id == 0 || (id == 42 && prepared)) {
                const std::string label = id == 0 ? "_Audio" : "Audio Track";
                std::get<2>(layout).emplace_back(Layout{42, {{"label", sdbus::Variant{label}}}, {}});
              }
              return std::tuple{1U, layout};
            }),
        sdbus::registerMethod("AboutToShow").implementedAs([&](std::int32_t id) {
          prepared = id == 42;
          return false;
        }),
        sdbus::registerMethod("Event").implementedAs([](std::int32_t, std::string, sdbus::Variant, std::uint32_t) {})
    ).forInterface("com.canonical.dbusmenu");
    app->enterEventLoopAsync();
    const auto call = [&](const char* method, auto... args) {
      proxy->callMethodAsync(method)
          .onInterface("com.canonical.AppMenu.Registrar")
          .withArguments(args...)
          .uponReplyInvoke([](std::optional<sdbus::Error> error) { TEST_CHECK(!error); });
    };
    call("RegisterWindow", 101U, sdbus::ObjectPath{"/MenuBar/1"});
    call("RegisterWindow", 102U, sdbus::ObjectPath{"/MenuBar/2"});
    waitFor(shell, [&] { return registrar.menuForWindow(102).has_value(); });
    TEST_CHECK(registrar.menuForWindow(101).has_value());
    TEST_CHECK(registrar.menuForWindow(101)->second == "/MenuBar/1");
    call("UnregisterWindow", 101U);
    call("RegisterWindow", 101U, sdbus::ObjectPath{"/MenuBar/3"});
    waitFor(shell, [&] {
      const auto match = registrar.menuForWindow(101);
      return match && match->first == sender && match->second == "/MenuBar/3";
    });
    TEST_CHECK(registrar.menuForWindow(102).has_value());
    TEST_CHECK(registrar.menuForWindow(102)->second == "/MenuBar/2");
    TEST_CHECK(!registrar.menuForWindow(103));

    DbusMenuClient client(shell.connection(), sender, "/MenuBar/3", [] {});
    waitFor(shell, [&] { return client.loaded(); });
    TEST_CHECK(client.root().children.size() == 1);
    TEST_CHECK(client.root().children.front().label == "Audio");
    bool shown = false;
    client.prepare(client.root().children.front(), [&](const DbusMenuNode& submenu) {
      TEST_CHECK(submenu.children.size() == 1);
      TEST_CHECK(submenu.children.front().label == "Audio Track");
      shown = true;
    });
    waitFor(shell, [&] { return shown; });
    app->leaveEventLoop();
  }
  waitFor(shell, [&] { return !registrar.menuForWindow(101) && !registrar.menuForWindow(102); });
}
