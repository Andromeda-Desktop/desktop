#include "compositors/workspace_backend.h"
#include "shell/dock/dock_launch.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "wayland/activation_requests.h"

#include <chrono>
#include <memory>

TEST_MAIN(dock_launch) {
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
  auto departed = launch;
  departed.attempt = std::make_shared<Attempt>(3, deadline);
  TEST_CHECK(!departed.originCurrent(5, "screen:2", "other"));
  TEST_CHECK(!departed.originCurrent(5, "screen:1", "other")); // A -> B -> A does not restore permission.
  TEST_CHECK(!departed.attempt->begin(Attempt::Stage::Process, now));
  departed.attempt = std::make_shared<Attempt>(4, deadline);
  TEST_CHECK(!departed.originCurrent(6, "screen:1", "other"));
  departed.attempt = std::make_shared<Attempt>(5, deadline);
  TEST_CHECK(!departed.originCurrent(5, "screen:1", "different"));
  const ToplevelInfo mapped{.identifier = "new", .order = 2, .exactIdentity = true};
  const ToplevelInfo original{.identifier = "other", .order = 1, .exactIdentity = true};
  const ToplevelInfo stale{.identifier = "gone", .order = 3, .exactIdentity = true};
  const ToplevelInfo legacy{.identifier = "wlr:42", .order = 4};
  const ToplevelInfo sibling{.identifier = "prior", .order = 5, .exactIdentity = true};
  launch.previous.push_back(sibling.order);
  using Stage = Attempt::Stage;
  std::vector<std::uint64_t> claims;
  TEST_CHECK(launch.observe({mapped}, "new", claims, now) == Result::Waiting);
  TEST_CHECK(launch.observe({}, {}, claims, deadline) == Result::Unconfirmed);
  for (const auto stage : {Stage::NotSent, Stage::Unconfirmed, Stage::Process, Stage::Bus}) {
    auto failed = launch;
    failed.attempt->stage = stage;
    claims.clear();
    TEST_CHECK(failed.observe({mapped}, "new", claims, deadline) == Result::Unconfirmed);
    TEST_CHECK(failed.observe({legacy}, {}, claims, deadline) == Result::Unconfirmed);
  }
  for (const auto stage : {Stage::BusAccepted, Stage::ProcessAccepted}) {
    auto accepted = launch;
    accepted.attempt->stage = stage;
    claims.clear();
    TEST_CHECK(accepted.observe({}, {}, claims, deadline) == Result::Unconfirmed);
    TEST_CHECK(accepted.observe({original}, "other", claims, deadline) == Result::Unconfirmed);
    TEST_CHECK(accepted.observe({sibling}, "prior", claims, deadline) == Result::Unconfirmed);
    TEST_CHECK(accepted.observe({stale}, "gone", claims, deadline) == Result::Unconfirmed);
    TEST_CHECK(accepted.observe({legacy}, {}, claims, deadline) == Result::Unconfirmed);
    TEST_CHECK(accepted.observe({mapped}, "other", claims, deadline) == Result::Unfocused);
    TEST_CHECK(accepted.observe({mapped}, "new", claims, now) == Result::Waiting);
    TEST_CHECK(accepted.observe({}, {}, claims, deadline) == Result::Presented);
    accepted.attempt->stage = Stage::Unconfirmed; // late systemd failure
    TEST_CHECK(accepted.observe({mapped}, "new", claims, deadline) == Result::Unconfirmed);
  }
  // A fresh map before the bus reply is remembered only for that dispatch. A second
  // click cannot reuse it either in this update or after the first observation retires.
  auto second = launch;
  second.attempt = std::make_shared<Attempt>(2, deadline + 1s);
  second.attempt->stage = Stage::ProcessAccepted;
  launch.attempt->stage = Stage::Bus;
  claims.clear();
  TEST_CHECK(launch.observe({mapped}, "new", claims, now) == Result::Waiting);
  TEST_CHECK(second.observe({mapped}, "new", claims, now) == Result::Waiting);
  TEST_CHECK(claims.size() == 1 && !second.witnessed);
  second.previous.insert(second.previous.end(), claims.begin(), claims.end());
  claims.clear();
  launch.attempt->accepted(Stage::Bus, Stage::BusAccepted);
  TEST_CHECK(launch.observe({}, {}, claims, deadline) == Result::Presented);
  TEST_CHECK(second.observe({mapped}, "new", claims, deadline + 1s) == Result::Unconfirmed);
  launch.attempt->stage = Stage::ProcessAccepted; // bus rejected, later Exec never mapped
  TEST_CHECK(launch.observe({}, {}, claims, deadline) == Result::Unconfirmed);

  launch.attempt->stage = Stage::Focus;
  launch.exactTarget = "prior";
  TEST_CHECK(launch.observe({mapped}, "new", claims, deadline) == Result::Unconfirmed);
  TEST_CHECK(launch.observe({sibling}, "prior", claims, now) == Result::Focused);
  launch.exactTarget.clear();
  launch.attempt->stage = Stage::Join;
  launch.recordPartial({"gone", "new", "other"}, {"other"});
  TEST_CHECK(launch.partial.size() == 1 && launch.canResolveJoin(mapped, true, now));
  TEST_CHECK(!launch.canResolveJoin(mapped, false, now));
  TEST_CHECK(!launch.canResolveJoin(mapped, true, deadline));
  TEST_CHECK(!launch.canResolveJoin(sibling, true, now));
  launch.partial.clear();
  launch.recordPartial({}, {"new"});
  TEST_CHECK(launch.canResolveJoin(mapped, true, now));
  launch.attempt->retired = true; // lock followed by unlock, identical focus/workspace/seat
  TEST_CHECK(!launch.canResolveJoin(mapped, true, now));
  TEST_CHECK(!launch.attempt->begin(Stage::Bus, now));
  TEST_CHECK(!launch.attempt->begin(Stage::Process, now));
  TEST_CHECK(!second.attempt->begin(Stage::Process, deadline + 1s));
  second.attempt->stage = Stage::Unconfirmed;
  second.attempt->accepted(Stage::Process, Stage::ProcessAccepted);
  TEST_CHECK(second.attempt->stage == Stage::Unconfirmed);
  return 0;
}
