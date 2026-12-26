#include "core/timer_manager.h"
#include "dbus/name_owner_watch.h"
#include "dbus/polkit/polkit_agent.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdlib>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <thread>

using namespace std::chrono_literals;

int main() {
  const auto* system = std::getenv("DBUS_SYSTEM_BUS_ADDRESS");
  const auto* session = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  TEST_CHECK(system && session && std::string_view(system) == session);
  const sdbus::ServiceName name{"org.freedesktop.PolicyKit1"};
  auto fake = sdbus::createSessionBusConnection();
  auto authority = sdbus::createObject(*fake, sdbus::ObjectPath{"/org/freedesktop/PolicyKit1/Authority"});
  using Subject = sdbus::Struct<std::string, std::map<std::string, sdbus::Variant>>;
  int registrations = 0;
  int removals = 0;
  int refusals = 0; // registrations still to refuse
  authority->addVTable(
      sdbus::registerMethod("RegisterAuthenticationAgent").implementedAs(
          [&](const Subject&, const std::string&, const std::string&) {
            ++registrations;
            if (refusals > 0) {
              --refusals;
              throw sdbus::Error{sdbus::Error::Name{"org.freedesktop.PolicyKit1.Error.Failed"}, "refused"};
            }
          }),
      sdbus::registerMethod("UnregisterAuthenticationAgent").implementedAs(
          [&](const Subject&, const std::string&) { ++removals; })
  ).forInterface("org.freedesktop.PolicyKit1.Authority");

  SystemBus bus;
  auto pump = [&](auto ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      TimerManager::instance().tick();
      while (fake->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(ready());
  };
  int successes = 0;
  const auto ready = [&](bool ok, const std::string&) {
    TEST_CHECK(ok);
    ++successes;
  };
  {
    PolkitAgent agent(bus);
    agent.setReadyCallback(ready);
    agent.start();
    bool observed = false;
    const auto barrier = NameOwnerWatch::name(bus.connection(), name, [&](const auto&, const auto&, const auto&) {
      observed = true;
    });
    pump([&] { return observed; });
    TEST_CHECK(!agent.registered() && successes == 0);
    agent.start();
    fake->requestName(name);
    pump([&] { return agent.registered(); });
    TEST_CHECK(successes == 1 && registrations == 1);
    fake->releaseName(name);
    pump([&] { return !agent.registered(); });
    fake->requestName(name);
    pump([&] { return agent.registered(); });
    TEST_CHECK(successes == 2 && registrations == 2);
  }
  pump([&] { return removals == 1; });
  {
    PolkitAgent agent(bus);
    agent.setReadyCallback(ready);
    agent.start();
    pump([&] { return agent.registered(); });
    TEST_CHECK(successes == 3 && registrations == 3);
  }
  pump([&] { return removals == 2; });
  {
    // A refused registration is tried again without a polkitd restart, and is not reported as the end of the agent.
    refusals = 1;
    PolkitAgent agent(bus);
    agent.setReadyCallback(ready);
    agent.start();
    pump([&] { return registrations == 4; });
    pump([&] { return agent.registered(); });
    TEST_CHECK(successes == 4 && registrations == 5);
  }
}
