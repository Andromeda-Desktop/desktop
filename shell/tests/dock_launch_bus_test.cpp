// On a private bus, a stand-in Files owner can decline a request before adoption,
// reply ambiguously, or hold a reply past the real transport's timeout.
#include "app_catalog/desktop_entry.h"
#include "system/desktop_entry_launch.h"
#include "tests/test_check.h"
#include "tests/test_deferred.h"

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <thread>

int main() {
  using namespace std::chrono_literals;
  using desktop_entry_launch::Attempt;
  using Stage = Attempt::Stage;
  const DesktopEntry app{.id = "dev.andromeda.TestLaunch", .exec = "/bin/true", .dbusActivatable = true};
  std::atomic<int> calls{0};
  auto bus = sdbus::createSessionBusConnection(sdbus::ServiceName{app.id});
  auto object = sdbus::createObject(*bus, sdbus::ObjectPath{"/dev/andromeda/TestLaunch"});
  object->addVTable(sdbus::registerMethod("Activate").implementedAs([&](const std::map<std::string, sdbus::Variant>& data) {
    const auto token = data.at("activation-token").get<std::string>();
    ++calls;
    if (token == "quit") throw sdbus::Error(sdbus::Error::Name{"dev.andromeda.Application.Quitting"}, "not adopted");
    if (token == "uncertain") throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.DBus.Error.Disconnected"}, "uncertain");
    if (token == "slow") std::this_thread::sleep_for(5500ms);
  })).forInterface("org.freedesktop.Application");
  bus->enterEventLoopAsync();

  int id = 0;
  auto dispatch = [&](const std::string& token, const auto deadline) {
    auto attempt = std::make_shared<Attempt>(++id, deadline);
    TEST_CHECK(desktop_entry_launch::launchEntry(app, {.activationToken = token, .attempt = attempt}));
    return attempt;
  };
  auto wait = [](const auto& attempt, Stage stage) {
    const auto end = Attempt::Clock::now() + 7s;
    while (Attempt::Clock::now() < end && attempt->stage != stage) {
      (void)runDeferredOnce(20ms);
    }
    TEST_CHECK(attempt->stage == stage);
  };
  wait(dispatch("late", Attempt::Clock::now()), Stage::NotSent);
  TEST_CHECK(calls == 0);
  wait(dispatch("quit", Attempt::Clock::now() + 8s), Stage::ProcessAccepted);
  TEST_CHECK(calls == 1);
  wait(dispatch("uncertain", Attempt::Clock::now() + 8s), Stage::Unconfirmed);
  TEST_CHECK(calls == 2);
  auto slow = dispatch("slow", Attempt::Clock::now() + 8s);
  wait(slow, Stage::Unconfirmed);
  TEST_CHECK(calls == 3);
  // A following request must still work after the delayed response. The previous
  // attempt remains unconfirmed, with no Exec on an ambiguous result.
  wait(dispatch("quit", Attempt::Clock::now() + 8s), Stage::ProcessAccepted);
  TEST_CHECK(calls == 4 && slow->stage == Stage::Unconfirmed);
  wait(dispatch("accepted", Attempt::Clock::now() + 8s), Stage::BusAccepted);
  TEST_CHECK(calls == 5);
  bus->leaveEventLoop();
}
