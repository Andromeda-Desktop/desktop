#include "dbus/appmenu/app_menu_registrar.h"
#include "dbus/session_bus.h"
#include "shell/bar/widgets/app_menu_source.h"
#include "shell/bar/widgets/dbus_menu_client.h"
#include "tests/test_check.h"

#include <chrono>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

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

  // Runs before the parent has any thread: registers a Qt 5 Wayland placeholder window from its own process once told.
  [[noreturn]] void otherProcess(int commands) {
    char byte = 0;
    if (::read(commands, &byte, 1) != 1) {
      ::_exit(1);
    }
    try {
      auto bus = sdbus::createSessionBusConnection();
      auto registrar = sdbus::createProxy(*bus, sdbus::ServiceName{"com.canonical.AppMenu.Registrar"},
                                          sdbus::ObjectPath{"/com/canonical/AppMenu/Registrar"});
      registrar->callMethod("RegisterWindow")
          .onInterface("com.canonical.AppMenu.Registrar")
          .withArguments(1U, sdbus::ObjectPath{"/MenuBar/9"});
      while (::read(commands, &byte, 1) > 0) {
      }
    } catch (const sdbus::Error&) {
      ::_exit(2);
    }
    ::_exit(0);
  }
} // namespace

int main() {
  int commands[2];
  TEST_CHECK(::pipe(commands) == 0);
  const pid_t other = ::fork();
  TEST_CHECK(other >= 0);
  if (other == 0) {
    ::close(commands[1]);
    otherProcess(commands[0]);
  }
  ::close(commands[0]);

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
    bool failSubmenuOnce = false;
    menu->addVTable(
        sdbus::registerMethod("GetLayout").implementedAs(
            [&](std::int32_t id, std::int32_t depth, std::vector<std::string>) {
              TEST_CHECK(depth == 1);
              if (attempts++ == 0 || (id == 42 && std::exchange(failSubmenuOnce, false))) {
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
    const auto exact = [&](std::uint32_t xid) {
      const WorkspaceWindow row{.windowId = "window", .pid = ::getpid(), .x11WindowId = xid};
      return windowAppMenuAddress(row, &registrar, AppMenuMatch::ExactWindow);
    };
    const auto original = exact(101);
    TEST_CHECK(original && original->path == "/MenuBar/1");
    TEST_CHECK(exact(102)->path == "/MenuBar/2");
    TEST_CHECK(!exact(103));
    call("UnregisterWindow", 101U);
    call("RegisterWindow", 101U, sdbus::ObjectPath{"/MenuBar/3"});
    waitFor(shell, [&] {
      const auto match = registrar.menuForWindow(101);
      return match && match->first == sender && match->second == "/MenuBar/3";
    });
    TEST_CHECK(registrar.menuForWindow(102).has_value());
    TEST_CHECK(registrar.menuForWindow(102)->second == "/MenuBar/2");
    TEST_CHECK(!registrar.menuForWindow(103));
    TEST_CHECK(appMenuKey(original, true) != appMenuKey(exact(101), true));
    TEST_CHECK(exact(102)->path == "/MenuBar/2");

    // QMainWindow::setMenuBar registers the new bar, then the old one's deleteLater unregisters the same id.
    call("RegisterWindow", 103U, sdbus::ObjectPath{"/MenuBar/7"});
    call("RegisterWindow", 103U, sdbus::ObjectPath{"/MenuBar/8"});
    call("UnregisterWindow", 103U);
    call("RegisterWindow", 104U, sdbus::ObjectPath{"/MenuBar/4"});
    waitFor(shell, [&] { return registrar.menuForWindow(104).has_value(); });
    TEST_CHECK(registrar.menuForWindow(103).has_value());
    TEST_CHECK(registrar.menuForWindow(103)->second == "/MenuBar/8");
    call("UnregisterWindow", 103U);
    waitFor(shell, [&] { return !registrar.menuForWindow(103); });

    // An id reused while an old client still holds it names the newest registration.
    auto reuser = sdbus::createSessionBusConnection();
    auto reuserProxy = sdbus::createProxy(*reuser, sdbus::ServiceName{"com.canonical.AppMenu.Registrar"},
                                          sdbus::ObjectPath{"/com/canonical/AppMenu/Registrar"});
    reuser->enterEventLoopAsync();
    call("RegisterWindow", 105U, sdbus::ObjectPath{"/MenuBar/5"});
    waitFor(shell, [&] { return registrar.menuForWindow(105).has_value(); });
    reuserProxy->callMethodAsync("RegisterWindow")
        .onInterface("com.canonical.AppMenu.Registrar")
        .withArguments(105U, sdbus::ObjectPath{"/MenuBar/6"})
        .uponReplyInvoke([](std::optional<sdbus::Error> error) { TEST_CHECK(!error); });
    waitFor(shell, [&] {
      const auto match = registrar.menuForWindow(105);
      return match && match->first == reuser->getUniqueName() && match->second == "/MenuBar/6";
    });
    reuserProxy->callMethodAsync("UnregisterWindow")
        .onInterface("com.canonical.AppMenu.Registrar")
        .withArguments(105U)
        .uponReplyInvoke([](std::optional<sdbus::Error> error) { TEST_CHECK(!error); });
    waitFor(shell, [&] {
      const auto match = registrar.menuForWindow(105);
      return match && match->first == sender && match->second == "/MenuBar/5";
    });
    reuser->leaveEventLoop();

    DbusMenuClient client(shell.connection(), sender, "/MenuBar/3", [] {});
    waitFor(shell, [&] { return client.loaded(); });
    TEST_CHECK(client.root().children.size() == 1);
    TEST_CHECK(client.root().children.front().label == "Audio");
    // A menu the user waits for gets one short attempt: no retry fills it in behind a late popup.
    bool timedOut = false;
    failSubmenuOnce = true;
    client.prepare(client.root().children.front(), [&](const DbusMenuNode& submenu) {
      TEST_CHECK(submenu.children.empty());
      timedOut = true;
    });
    waitFor(shell, [&] { return timedOut; });
    bool shown = false;
    client.prepare(client.root().children.front(), [&](const DbusMenuNode& submenu) {
      TEST_CHECK(submenu.children.size() == 1);
      TEST_CHECK(submenu.children.front().label == "Audio Track");
      shown = true;
    });
    waitFor(shell, [&] { return shown; });
    app->leaveEventLoop();
  }
  waitFor(shell, [&] {
    return !registrar.menuForWindow(101) && !registrar.menuForWindow(102) && !registrar.menuForWindow(104)
        && !registrar.menuForWindow(105);
  });

  // Qt 5 on Wayland registers each window under one placeholder id: a process's menu is its only one.
  {
    TEST_CHECK(::write(commands[1], "g", 1) == 1);
    auto app = sdbus::createSessionBusConnection();
    const auto sender = app->getUniqueName();
    auto proxy = sdbus::createProxy(*app, sdbus::ServiceName{"com.canonical.AppMenu.Registrar"},
                                   sdbus::ObjectPath{"/com/canonical/AppMenu/Registrar"});
    app->enterEventLoopAsync();
    const auto call = [&](const char* method, auto... args) {
      proxy->callMethodAsync(method)
          .onInterface("com.canonical.AppMenu.Registrar")
          .withArguments(args...)
          .uponReplyInvoke([](std::optional<sdbus::Error> error) { TEST_CHECK(!error); });
    };
    const auto self = static_cast<std::int32_t>(::getpid());
    const auto path = [&](std::int32_t pid) {
      const auto match = registrar.menuForProcess(pid);
      return match.has_value() ? match->second : std::string{};
    };
    waitFor(shell, [&] { return path(other) == "/MenuBar/9"; });
    TEST_CHECK(!registrar.menuForProcess(self));
    call("RegisterWindow", 1U, sdbus::ObjectPath{"/MenuBar/5"});
    waitFor(shell, [&] { return path(self) == "/MenuBar/5"; });
    TEST_CHECK(registrar.menuForProcess(self)->first == sender);
    WorkspaceWindow row{.windowId = "wayland", .pid = self};
    TEST_CHECK(windowAppMenuAddress(row, &registrar, AppMenuMatch::AllowProcess)->path == "/MenuBar/5");
    TEST_CHECK(!windowAppMenuAddress(row, &registrar, AppMenuMatch::ExactWindow));
    row.appMenu = WindowAppMenu{.service = sender, .path = "/MenuBar/11"};
    TEST_CHECK(windowAppMenuAddress(row, &registrar, AppMenuMatch::ExactWindow) == row.appMenu);
    TEST_CHECK(!windowAppMenuAddress(std::nullopt, &registrar, AppMenuMatch::ExactWindow));
    // Two windows of the process: which menu is whose is unknown.
    call("RegisterWindow", 1U, sdbus::ObjectPath{"/MenuBar/6"});
    waitFor(shell, [&] { return !registrar.menuForProcess(self); });
    TEST_CHECK(path(other) == "/MenuBar/9");
    call("UnregisterWindow", 1U);
    waitFor(shell, [&] { return path(self) == "/MenuBar/6"; });
    call("RegisterWindow", 2U, sdbus::ObjectPath{"/MenuBar/10"});
    waitFor(shell, [&] { return !registrar.menuForProcess(self); });
    TEST_CHECK(!registrar.menuForProcess(0));
    app->leaveEventLoop();
  }
  waitFor(shell, [&] { return !registrar.menuForProcess(::getpid()); });
  ::close(commands[1]);
  int status = 0;
  TEST_CHECK(::waitpid(other, &status, 0) == other);
  TEST_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  waitFor(shell, [&] { return !registrar.menuForProcess(other); });
}
