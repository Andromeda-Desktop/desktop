// What a client sets over org.andromeda.Compositor1.Apps ends with the client: when it leaves the bus, and also when the
// bus itself goes, after which no signal names the old owner.
#include "server/apps_bus.h"

#include "check.h"
#include "private_bus.h"
#include "qos/holds.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <systemd/sd-bus.h>
#include <wayland-server-core.h>

using andromeda::AppsBus;
using andromeda::qos::registry;

namespace {

  constexpr const char* kUnit = "app-org.example.Editor-1.scope";

  // The program whose holds and caps the test follows, on a connection of its own.
  class Caller {
  public:
    explicit Caller(const std::string& address) {
      if (sd_bus_new(&m_bus) < 0
          || sd_bus_set_address(m_bus, address.c_str()) < 0
          || sd_bus_set_bus_client(m_bus, 1) < 0
          || sd_bus_start(m_bus) < 0) {
        std::perror("caller bus");
        std::exit(2);
      }
    }
    ~Caller() { sd_bus_flush_close_unref(m_bus); }
    Caller(const Caller&) = delete;
    Caller& operator=(const Caller&) = delete;

    template <typename... Args> void call(const char* method, const char* types, Args... args) {
      sd_bus_call_method_async(
          m_bus, nullptr, "org.andromeda.Compositor1", "/org/andromeda/Compositor1/Apps",
          "org.andromeda.Compositor1.Apps", method, nullptr, nullptr, types, args...
      );
    }
    void process() {
      while (sd_bus_process(m_bus, nullptr) > 0) {
      }
    }

  private:
    sd_bus* m_bus = nullptr;
  };

  struct Fixture {
    Fixture() {
      std::filesystem::create_directories(dir);
      daemon.address = "unix:path=" + (dir / "bus").string();
      daemon.start();
      setenv("DBUS_SESSION_BUS_ADDRESS", daemon.address.c_str(), 1);
      unsetenv("ANDROMEDA_COMPOSITOR_BUS_NAME");
      display = wl_display_create();
      registry() = {};
      registry().apps[kUnit] = {};
      registry().changed = [this] { ++evaluations; };
    }
    ~Fixture() {
      registry() = {};
      wl_display_destroy(display);
      daemon.stop();
      std::filesystem::remove_all(dir);
    }

    bool runUntil(const std::function<bool()>& done, Caller* caller = nullptr) const {
      const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(6);
      while (!done()) {
        if (std::chrono::steady_clock::now() >= end) {
          return false;
        }
        wl_event_loop_dispatch(wl_display_get_event_loop(display), 5);
        if (caller != nullptr) {
          caller->process();
        }
      }
      return true;
    }

    // Asks for everything a client can hold, until the compositor has all of it.
    bool holdEverything(Caller& caller) const {
      if (!runUntil([] { return registry().busNames.contains("org.andromeda.Compositor1"); }, &caller)) {
        return false;
      }
      caller.call("SetRefreshCap", "u", 60U);
      caller.call("SetHiddenFpsCap", "u", 1U);
      caller.call("SetFreezeHidden", "b", 1);
      caller.call("HoldTier", "sss", kUnit, "T3", "test");
      return runUntil([] { return !registry().holds.empty(); }, &caller)
          && registry().refreshCap == 60
          && registry().hiddenFpsCap == 1
          && registry().freezeHidden;
    }

    static bool nothingHeld() {
      const auto& now = registry();
      return now.holds.empty()
          && now.refreshCap == 0
          && now.refreshCapOwner.empty()
          && now.hiddenFpsCap == 0
          && now.fpsCapOwner.empty()
          && !now.freezeHidden
          && now.freezeHiddenOwner.empty();
    }

    std::filesystem::path dir = std::filesystem::temp_directory_path() / ("apps-bus-" + std::to_string(getpid()));
    PrivateBus daemon;
    wl_display* display = nullptr;
    int evaluations = 0;
  };

} // namespace

ANDROMEDA_TEST(aClientThatLeavesTheBusTakesWhatItSetWithIt) {
  Fixture fixture;
  int capChanges = 0;
  AppsBus apps(fixture.display, {}, [&] { ++capChanges; });
  {
    Caller caller(fixture.daemon.address);
    CHECK(fixture.holdEverything(caller));
    CHECK(capChanges == 1);
  }
  fixture.evaluations = 0;
  CHECK(fixture.runUntil(Fixture::nothingHeld));
  CHECK(capChanges == 2);
  CHECK(fixture.evaluations > 0);
}

ANDROMEDA_TEST(aLostBusEndsWhatItsClientsSet) {
  Fixture fixture;
  int capChanges = 0;
  AppsBus apps(fixture.display, {}, [&] { ++capChanges; });
  Caller caller(fixture.daemon.address);
  CHECK(fixture.holdEverything(caller));

  fixture.evaluations = 0;
  fixture.daemon.stop();
  CHECK(fixture.runUntil(Fixture::nothingHeld));
  CHECK(capChanges == 2);
  CHECK(fixture.evaluations > 0);

  // The new connection starts from nothing and takes holds again.
  std::filesystem::remove(fixture.dir / "bus");
  registry().busNames.clear();
  fixture.daemon.start();
  Caller again(fixture.daemon.address);
  CHECK(fixture.holdEverything(again));
}

int main() { return RUN_TESTS(); }
