// What the Store says about an app whose install was refused, over a stand-in store service on a private bus (meson runs
// it under dbus-run-session).
#include "core/deferred_call.h"
#include "dbus/session_bus.h"
#include "store_data.h"

#include <chrono>
#include <map>
#include <mutex>
#include <print>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

namespace {
  using Row = std::map<std::string, sdbus::Variant>;
  using Kind = StoreData::State::Kind;
  constexpr auto kInterface = "org.andromeda.Store1";
  const std::string kApp = "org.kde.krita";

  int failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "store_state_dbus_test: {}", what);
      ++failures;
    }
  }

  bool pump(SessionBus& bus, const auto& done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done() && std::chrono::steady_clock::now() < until) {
      bus.processPendingEvents();
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return done();
  }
} // namespace

int main() {
  std::mutex mutex;
  std::vector<Row> yours; // what the service lists as installed
  auto service = sdbus::createSessionBusConnection(sdbus::ServiceName{kInterface});
  auto object = sdbus::createObject(*service, sdbus::ObjectPath{"/org/andromeda/Store1"});
  object
      ->addVTable(
          sdbus::registerMethod("Yours").implementedAs([&] {
            const std::scoped_lock lock(mutex);
            return yours;
          }),
          sdbus::registerMethod("Install").implementedAs([](const std::string&) -> std::uint32_t {
            throw sdbus::Error(sdbus::Error::Name{"org.andromeda.Store1.Error.Offline"}, "no network");
          }),
          sdbus::registerSignal("InstalledChanged")
      )
      .forInterface(kInterface);
  service->enterEventLoopAsync();
  const auto list = [&](std::vector<Row> rows) {
    {
      const std::scoped_lock lock(mutex);
      yours = std::move(rows);
    }
    object->emitSignal("InstalledChanged").onInterface(kInterface);
  };

  SessionBus bus;
  StoreData data(bus, {.changed = [] {}, .answered = [](const std::string&) {}, .jobs = [] {},
                       .stayed = [](const std::string&, bool) {}});
  const auto kind = [&] { return data.state(kApp).kind; };

  data.install(kApp);
  expect(pump(bus, [&] { return kind() == Kind::Failed; }), "a refused install does not show as failed");

  // The app comes from somewhere else, say a terminal.
  list({{{"id", sdbus::Variant(kApp)}, {"name", sdbus::Variant(std::string("Krita"))}}});
  expect(pump(bus, [&] { return data.installed(kApp) != nullptr; }), "the app is not listed as installed");
  expect(kind() == Kind::Installed, "an installed app still shows as failed");
  list({});
  expect(pump(bus, [&] { return data.installed(kApp) == nullptr; }), "the app is still listed as installed");
  expect(kind() == Kind::Available, "an old refusal shows again once the app is removed");

  if (failures == 0) {
    std::println("store_state_dbus_test: all passed");
  }
  return failures == 0 ? 0 : 1;
}
