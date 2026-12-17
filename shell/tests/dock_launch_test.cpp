#include "compositors/workspace_backend.h"
#include "shell/dock/dock_launch.h"
#include "tests/test_check.h"
#include "wayland/activation_requests.h"

#include <chrono>
#include <memory>

int main() {
  using namespace std::chrono_literals;
  using desktop_entry_launch::Attempt;
  using desktop_entry_launch::mayFallbackToExec;
  using shell::dock::LaunchObservation;
  using Result = LaunchObservation::Result;
  using enum compositors::WindowActionResult;

  TEST_CHECK(compositors::classifyFocusError("a", "unknown window: a") == Missing);
  TEST_CHECK(compositors::classifyFocusError("a", "unknown window: ab") == Unconfirmed);
  TEST_CHECK(compositors::classifyFocusError("a", "") == Unconfirmed);
  TEST_CHECK(compositors::classifyFocusError("a", "denied") == Unconfirmed);
  TEST_CHECK(mayFallbackToExec("dev.andromeda.Application.Quitting"));
  TEST_CHECK(mayFallbackToExec("org.freedesktop.DBus.Error.NameHasNoOwner"));
  TEST_CHECK(!mayFallbackToExec("org.freedesktop.DBus.Error.NoReply"));
  TEST_CHECK(!mayFallbackToExec("org.freedesktop.DBus.Error.Disconnected"));
  TEST_CHECK(!mayFallbackToExec("org.freedesktop.DBus.Error.Timeout"));

  // Feed the production one-shot timer and reply path with opaque proxy stand-ins.
  // No server, sleeps or races are required to check either ordering.
  using Requests = wayland::ActivationRequests;
  Requests requests;
  int destroyed = 0;
  auto* proxy = reinterpret_cast<Requests::Token*>(&destroyed);
  auto destroy = [](Requests::Token* token) { ++*reinterpret_cast<int*>(token); };
  std::vector<std::string> replies;
  auto done = [&](std::string value) {
    TEST_CHECK(destroyed > static_cast<int>(replies.size()));
    replies.push_back(value);
  };
  requests.add(proxy, destroy, done);
  requests.add(proxy, destroy, done, 0ms); // Duplicate registration cannot destroy a live request.
  TEST_CHECK(destroyed == 0);
  requests.finish(proxy, "valid");
  requests.finish(proxy, "duplicate");
  TEST_CHECK(destroyed == 1 && replies.size() == 1 && replies.back() == "valid");
  requests.add(proxy, destroy, done, 0ms);
  TimerManager::instance().tick();
  requests.finish(proxy, "late");
  TEST_CHECK(destroyed == 2 && replies.size() == 2 && replies.back().empty());
  requests.add(proxy, destroy, done, 0ms);
  requests.finish(proxy, "late-before-tick");
  TimerManager::instance().tick();
  TEST_CHECK(destroyed == 3 && replies.size() == 3 && replies.back().empty());
  requests.add(proxy, destroy, done, 0ms);
  requests.clear();
  TimerManager::instance().tick();
  TEST_CHECK(destroyed == 4 && replies.size() == 3);

  const auto now = Attempt::Clock::time_point{};
  const auto deadline = now + 8s;
  LaunchObservation launch{
      .attempt = std::make_shared<Attempt>(1, deadline),
      .previous = {1},
      .missing = {"gone"},
      .serial = 5,
      .workspace = "screen:1",
      .initialFocus = "other",
      .exact = true,
  };
  TEST_CHECK(launch.originCurrent(5, "screen:1", "other"));
  TEST_CHECK(!launch.originCurrent(6, "screen:1", "other"));
  TEST_CHECK(!launch.originCurrent(5, "screen:2", "other"));
  TEST_CHECK(!launch.originCurrent(5, "screen:1", "different"));
  const ToplevelInfo mapped{.identifier = "new", .order = 2, .exactIdentity = true};
  const ToplevelInfo original{.identifier = "other", .order = 1, .exactIdentity = true};
  const ToplevelInfo stale{.identifier = "gone", .order = 3, .exactIdentity = true};
  const ToplevelInfo legacy{.identifier = "wlr:42", .order = 4};
  TEST_CHECK(launch.observe({mapped}, "new", true, now) == Result::Waiting);
  TEST_CHECK(launch.observe({}, {}, true, deadline) == Result::Unconfirmed);
  // Neither a bus ACK, a PID, nor an ambiguous failure is a presentation receipt.
  for (const auto stage : {Attempt::Stage::Bus, Attempt::Stage::Process, Attempt::Stage::Unconfirmed}) {
    launch.attempt->stage = stage;
    TEST_CHECK(launch.observe({}, {}, true, now) == Result::Waiting);
    TEST_CHECK(launch.observe({}, {}, true, deadline) == Result::Unconfirmed);
    TEST_CHECK(launch.observe({original}, "other", true, deadline) == Result::Unconfirmed);
    TEST_CHECK(launch.observe({stale}, "gone", true, deadline) == Result::Unconfirmed);
    TEST_CHECK(launch.observe({legacy}, {}, true, deadline) == Result::Unconfirmed);
    TEST_CHECK(launch.observe({mapped}, "other", true, now) == Result::Waiting);
    TEST_CHECK(launch.observe({mapped}, "other", false, deadline) == Result::Unfocused);
    TEST_CHECK(launch.observe({mapped}, "new", false, now) == Result::Focused);
  }
  launch.exactTarget = "different";
  TEST_CHECK(launch.observe({mapped}, "new", true, deadline) == Result::Unconfirmed);
  launch.exactTarget.clear();
  launch.exact = false;
  TEST_CHECK(launch.observe({legacy}, {}, true, now) == Result::RaiseLegacy);
  TEST_CHECK(launch.observe({legacy}, {}, false, now) == Result::Waiting);
  TEST_CHECK(launch.observe({legacy}, {}, true, deadline) == Result::Unfocused);
  launch.previous.push_back(legacy.order);
  TEST_CHECK(launch.observe({legacy}, {}, true, now) == Result::Waiting);
  // A delayed fallback must never start after the gesture's terminal deadline.
  TEST_CHECK(!launch.attempt->begin(Attempt::Stage::Process, deadline));
  TEST_CHECK(launch.observe({mapped}, "new", true, deadline) == Result::Unconfirmed);
  Attempt parallel(2, deadline);
  TEST_CHECK(parallel.begin(Attempt::Stage::Bus, now));
  TEST_CHECK(launch.attempt->stage == Attempt::Stage::NotSent);
}
