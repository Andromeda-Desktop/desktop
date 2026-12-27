#include "core/deferred_call.h"
#include "core/timer_manager.h"
#include "dbus/session_bus.h"
#include "dbus/tray/tray_service.h"
#include "tests/test_check.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

namespace {
  constexpr auto kWatcherInterface = "org.kde.StatusNotifierWatcher";
  constexpr auto kItemInterface = "org.kde.StatusNotifierItem";

  void runDeferredCalls() {
    for (auto& callback : DeferredCall::takePending()) {
      callback();
    }
  }

  template <typename Predicate> bool drainUntil(SessionBus& bus, Predicate&& ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      bus.processPendingEvents();
      runDeferredCalls();
      TimerManager::instance().tick();
      if (std::invoke(ready)) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return std::invoke(ready);
  }
} // namespace

int main(int argc, char** argv) {
  TEST_CHECK(argc == 2);
  const std::string mode{argv[1]};
  TEST_CHECK(
      mode == "discovery" || mode == "registration" || mode == "vanished" || mode == "connections" || mode == "takeover"
  );
  if (mode == "connections") {
    SessionBus bus;
    TrayService tray(bus);
    tray.start();
    runDeferredCalls();
    // Chromium serves each further icon from its own connection on the same path; one connection that registers
    // under a second name stays one item.
    std::vector<std::unique_ptr<sdbus::IConnection>> connections;
    std::vector<std::unique_ptr<sdbus::IObject>> objects;
    const auto registerAs = [&](sdbus::IConnection& connection, const std::string& service) {
      auto watcher = sdbus::createProxy(
          connection, sdbus::ServiceName{kWatcherInterface}, sdbus::ObjectPath{"/StatusNotifierWatcher"}
      );
      watcher->callMethod("RegisterStatusNotifierItem")
          .onInterface(kWatcherInterface)
          .withArguments(service)
          .dontExpectReply();
    };
    const auto addItem = [&]() {
      auto& connection = connections.emplace_back(sdbus::createSessionBusConnection());
      auto& object = objects.emplace_back(sdbus::createObject(*connection, sdbus::ObjectPath{"/StatusNotifierItem"}));
      object->addVTable(sdbus::registerProperty("IconName").withGetter([]() { return std::string{"test-tray-icon"}; }))
          .forInterface(kItemInterface);
      connection->enterEventLoopAsync();
      registerAs(*connection, connection->getUniqueName());
    };
    addItem();
    addItem();
    TEST_CHECK(drainUntil(bus, [&]() { return tray.itemCount() == 2; }));
    const sdbus::ServiceName alias{"org.kde.StatusNotifierItem-4243-1"};
    connections.front()->requestName(alias);
    registerAs(*connections.front(), std::string{alias});
    // The watcher handles registrations in order, so the third item lands after the alias.
    addItem();
    TEST_CHECK(drainUntil(bus, [&]() { return tray.itemCount() >= 3; }));
    TEST_CHECK(tray.itemCount() == 3);
    for (auto& connection : connections) {
      connection->leaveEventLoop();
    }
    return 0;
  }
  if (mode == "takeover") {
    // Another program is the watcher when the shell starts, and knows one item.
    const std::vector<std::string> known{"org.example.Sync/StatusNotifierItem"};
    auto app = sdbus::createSessionBusConnection();
    app->requestName(sdbus::ServiceName{"org.example.Sync"});
    auto appItem = sdbus::createObject(*app, sdbus::ObjectPath{"/StatusNotifierItem"});
    appItem->addVTable(sdbus::registerProperty("IconName").withGetter([]() { return std::string{"test-tray-icon"}; })
    ).forInterface(kItemInterface);
    app->enterEventLoopAsync();
    auto outside = sdbus::createSessionBusConnection();
    auto outsideWatcher = sdbus::createObject(*outside, sdbus::ObjectPath{"/StatusNotifierWatcher"});
    outsideWatcher
        ->addVTable(
            sdbus::registerMethod("RegisterStatusNotifierHost").implementedAs([](const std::string&) {}),
            sdbus::registerProperty("RegisteredStatusNotifierItems").withGetter([&known]() { return known; })
        )
        .forInterface(kWatcherInterface);
    outside->requestName(sdbus::ServiceName{kWatcherInterface});
    outside->enterEventLoopAsync();

    SessionBus bus;
    TrayService tray(bus);
    tray.start();
    TEST_CHECK(drainUntil(bus, [&]() { return tray.itemCount() == 1; }));

    // It leaves for good: the known item is back without registering again, and a new one finds a watcher.
    outside->releaseName(sdbus::ServiceName{kWatcherInterface});
    TEST_CHECK(drainUntil(bus, [&]() { return tray.itemCount() == 0; }));
    TEST_CHECK(drainUntil(bus, [&]() { return tray.itemCount() == 1; }));
    auto late = sdbus::createSessionBusConnection();
    sdbus::createProxy(*late, sdbus::ServiceName{kWatcherInterface}, sdbus::ObjectPath{"/StatusNotifierWatcher"})
        ->callMethod("RegisterStatusNotifierItem")
        .onInterface(kWatcherInterface)
        .withArguments(std::string{"/StatusNotifierItem"})
        .dontExpectReply();
    TEST_CHECK(drainUntil(bus, [&]() { return tray.itemCount() == 2; }));
    outside->leaveEventLoop();
    app->leaveEventLoop();
    return 0;
  }
  if (mode == "vanished") {
    SessionBus bus;
    TrayService tray(bus);
    tray.start();
    runDeferredCalls();
    // The owner registers a path and exits: the shell handles the registration after NameOwnerChanged.
    {
      auto owner = sdbus::createSessionBusConnection();
      auto watcher = sdbus::createProxy(
          *owner, sdbus::ServiceName{kWatcherInterface}, sdbus::ObjectPath{"/StatusNotifierWatcher"}
      );
      watcher->callMethod("RegisterStatusNotifierItem")
          .onInterface(kWatcherInterface)
          .withArguments(std::string{"/StatusNotifierItem"})
          .dontExpectReply();
    }
    TEST_CHECK(drainUntil(bus, [&]() { return tray.itemCount() == 1; }));
    TEST_CHECK(drainUntil(bus, [&]() { return tray.itemCount() == 0; }));
    return 0;
  }
  const bool discovery = mode == "discovery";
  auto itemConnection = sdbus::createSessionBusConnection();
  const sdbus::ServiceName itemName{"org.kde.StatusNotifierItem-4242-1"};
  if (discovery) {
    itemConnection->requestName(itemName);
  }
  auto item = sdbus::createObject(*itemConnection, sdbus::ObjectPath{"/StatusNotifierItem"});
  item->addVTable(
          sdbus::registerProperty("IconName").withGetter([]() { return std::string{"test-tray-icon"}; })
  ).forInterface(kItemInterface);
  itemConnection->enterEventLoopAsync();

  SessionBus bus;
  TrayService tray(bus);
  tray.start();
  runDeferredCalls();

  auto watcher = sdbus::createProxy(
      *itemConnection, sdbus::ServiceName{kWatcherInterface}, sdbus::ObjectPath{"/StatusNotifierWatcher"}
  );
  std::atomic<bool> acknowledged = false;
  std::atomic<bool> registrationFailed = false;
  const std::string uniqueName = itemConnection->getUniqueName();
  auto registerItem = [&]() {
    acknowledged = false;
    watcher->callMethodAsync("RegisterStatusNotifierItem")
        .onInterface(kWatcherInterface)
        .withArguments(uniqueName)
        .uponReplyInvoke([&](std::optional<sdbus::Error> error) {
          registrationFailed = error.has_value();
          acknowledged = true;
        });
    // Stop dispatching once the watcher has queued this registration, leaving
    // any owner-check reply pending while the simulated startup frame runs.
    std::vector<std::function<void()>> registrationCalls;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (registrationCalls.empty() && std::chrono::steady_clock::now() < deadline) {
      bus.processPendingEvents();
      registrationCalls = DeferredCall::takePending();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    TEST_CHECK(!registrationCalls.empty());
    for (auto& callback : registrationCalls) {
      callback();
    }
    TimerManager::instance().tick();
    while (!acknowledged && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    TEST_CHECK(acknowledged);
    TEST_CHECK(!registrationFailed);
  };

  if (!discovery) {
    registerItem();
  }

  // A busy startup frame can delay dispatch even when the bus daemon replied
  // immediately. An acknowledged item and startup discovery must survive this.
  std::this_thread::sleep_for(std::chrono::milliseconds(350));
  TEST_CHECK(drainUntil(bus, [&]() {
    const auto items = tray.items();
    return items.size() == 1 && items.front().iconName == "test-tray-icon";
  }));

  if (!discovery) {
    registerItem();
    TEST_CHECK(drainUntil(bus, [&]() { return tray.itemCount() == 1; }));
    TEST_CHECK(tray.items().front().busName == uniqueName);
  } else {
    TEST_CHECK(tray.items().front().busName == std::string{itemName});
  }
  itemConnection->leaveEventLoop();
}
