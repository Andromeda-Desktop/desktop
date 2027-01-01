#include "session/session_action_runner.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "tests/test_deferred.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <poll.h>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

  // The runner keeps this reference for logout only, which this test never runs.
  CompositorPlatform& unusedPlatform() {
    static int storage = 0;
    return *reinterpret_cast<CompositorPlatform*>(&storage);
  }

  SessionAction action(const char* name) { return {.action = name}; }

  enum class Ask : std::uint8_t {
    Suspend,
    UnlockedSuspend,
    Reboot,
    Shutdown,
    Hibernate,
    InvokeSuspend,
    InvokeHibernate,
    InvokeSleepThenHibernate,
    InvokeReboot,
    InvokeShutdown,
    Count,
  };

  // A hook or an update wait the runner asked for and that has not answered.
  struct Owed {
    int runner = 0; // an older runner's answer changes nothing
    bool command = false; // a shell command of its own, which frees the power slot when it starts
    std::function<void(bool)> done;
  };

  // A worker's result that the main loop has not run yet.
  struct Result {
    int runner = 0;
    std::function<void()> run;
  };

  template <typename T> T takeAt(std::vector<T>& from, std::size_t index) {
    T out = std::move(from[index]);
    from.erase(from.begin() + static_cast<std::ptrdiff_t>(index));
    return out;
  }

  void runPosted() {
    for (auto& call : DeferredCall::takePending()) {
      call();
    }
  }

  // The one thing a started power call posts; nothing else is queued when it starts.
  std::function<void()> workerResult() {
    for (;;) {
      auto calls = DeferredCall::takePending();
      if (!calls.empty()) {
        TEST_CHECK(calls.size() == 1);
        return std::move(calls.front());
      }
      pollfd pfd{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
      TEST_CHECK(poll(&pfd, 1, 5000) == 1);
      DeferredCall::drainWakeFd();
    }
  }

  // The runner with its hooks, lock and workers, each answering when the sequence says so.
  struct PowerWorld {
    std::unique_ptr<SessionActionRunner> runner;
    int generation = 0;
    bool holding = false;
    bool suspendWorks = false;
    // The request that holds the current runner's power slot; -1 when it is free.
    int slot = -1;
    bool slotWorks = false;
    bool slotSkipsLock = false;
    std::vector<bool> listens; // per request: it passed a `failed` callback
    std::vector<int> answered;
    std::vector<int> expected;
    std::vector<Owed> waits;
    std::vector<Owed> hooks;
    std::vector<std::function<void(bool)>> newWaits;
    std::vector<std::function<void(bool)>> newHooks;
    std::vector<Result> results;
    std::vector<std::function<void()>> lockedThen;
    std::vector<int> lockRequests;
    int arms = 0;
    int expectedArms = 0;
    int aborts = 0;
    int expectedAborts = 0;
    int grants = 0;
    int expectedGrants = 0;

    // A new runner, as after a restart of its process; what the old one asked for stays out.
    void restart() {
      SessionActionHooks actionHooks;
      const auto hook = [this](std::function<void(bool)> done) { newHooks.push_back(std::move(done)); };
      actionHooks.onReboot = hook;
      actionHooks.onShutdown = hook;
      actionHooks.onWait = [this](const SessionAction&, std::function<void(bool)> done) {
        newWaits.push_back(std::move(done));
      };
      actionHooks.onHold = [this](std::string_view) { return holding; };
      actionHooks.onBeforeUnlockedSuspend = [this] { ++arms; };
      actionHooks.onUnlockedSuspendAborted = [this] { ++aborts; };
      SessionLock lock{
          .lock = [] { return true; },
          .lockDown = [] { return true; },
          .runAfterLocked = [this](std::function<void()> then) { lockedThen.push_back(std::move(then)); },
          .prepareForSleep = [] {},
      };
      runner = std::make_unique<SessionActionRunner>(unusedPlatform(), std::move(lock), std::move(actionHooks));
      ++generation;
      slot = -1;
      lockedThen.clear();
      lockRequests.clear();
      configure();
    }

    // Every action has an override, so nothing reaches logind; an empty one fails without starting a process.
    void configure() {
      runner->setPowerConfig(
          {.suspend = suspendWorks ? "true" : "",
           .reboot = "",
           .shutdown = "",
           .hibernate = "",
           .suspendThenHibernate = ""}
      );
    }

    int newRequest(bool listening) {
      listens.push_back(listening);
      answered.push_back(0);
      expected.push_back(0);
      return static_cast<int>(listens.size()) - 1;
    }

    std::function<void()> failedOf(int id) {
      if (!listens[static_cast<std::size_t>(id)]) {
        return {};
      }
      return [this, id] { ++answered[static_cast<std::size_t>(id)]; };
    }

    void refuse(int id) { expected[static_cast<std::size_t>(id)] = listens[static_cast<std::size_t>(id)] ? 1 : 0; }

    void start() {
      if (slotSkipsLock) {
        ++expectedArms;
      }
      results.push_back({.runner = generation, .run = workerResult()});
    }

    void take(std::vector<std::function<void(bool)>>& asked, std::vector<Owed>& owed, bool command) {
      TEST_CHECK(asked.size() == 1);
      owed.push_back({.runner = generation, .command = command, .done = std::move(asked.front())});
      asked.clear();
    }

    // The runner's answer to a request it was just given.
    void requested(Ask ask, int id) {
      const bool ends =
          ask == Ask::Reboot || ask == Ask::Shutdown || ask == Ask::InvokeReboot || ask == Ask::InvokeShutdown;
      if ((ends && holding) || slot >= 0) {
        refuse(id);
        return;
      }
      slot = id;
      slotWorks = suspendWorks
          && (ask == Ask::Suspend || ask == Ask::UnlockedSuspend || ask == Ask::InvokeSuspend);
      slotSkipsLock = ask == Ask::UnlockedSuspend;
      if (ask == Ask::InvokeReboot || ask == Ask::InvokeShutdown) {
        take(newWaits, waits, false);
      } else {
        start();
      }
    }

    void request(Ask ask, bool listening) {
      const int id = newRequest(listening);
      const auto failed = failedOf(id);
      switch (ask) {
      case Ask::Suspend:
        runner->requestSuspend(failed);
        break;
      case Ask::UnlockedSuspend:
        runner->requestSuspendWithoutLock(failed);
        break;
      case Ask::Reboot:
        runner->requestReboot(failed);
        break;
      case Ask::Shutdown:
        runner->requestShutdown(failed);
        break;
      case Ask::Hibernate:
        runner->requestHibernate(failed);
        break;
      case Ask::InvokeSuspend:
        runner->invoke(action("suspend"), failed);
        break;
      case Ask::InvokeHibernate:
        runner->invoke(action("hibernate"), failed);
        break;
      case Ask::InvokeSleepThenHibernate:
        runner->invoke(action("suspend_then_hibernate"), failed);
        break;
      case Ask::InvokeReboot:
        runner->invoke(action("reboot"), failed);
        break;
      case Ask::InvokeShutdown:
        runner->invoke(action("shutdown"), failed);
        break;
      case Ask::Count:
        break;
      }
      requested(ask, id);
    }

    void command() {
      const int id = newRequest(false);
      runner->invoke({.action = "reboot", .command = "true"});
      if (!holding && slot < 0) {
        slot = id;
        take(newWaits, waits, true);
      }
    }

    void lockThenSuspend() {
      const int id = newRequest(true);
      runner->lockThenSuspend(failedOf(id));
      lockRequests.push_back(id);
      TEST_CHECK(lockedThen.size() == lockRequests.size());
    }

    void locked(std::size_t index) {
      const int id = takeAt(lockRequests, index);
      takeAt(lockedThen, index)();
      requested(Ask::Suspend, id);
    }

    void answerWait(std::size_t index, bool held) {
      Owed owed = takeAt(waits, index);
      owed.done(held);
      if (owed.runner != generation) {
        return;
      }
      if (!held) {
        take(newHooks, hooks, owed.command);
      } else {
        refuse(slot);
        slot = -1;
      }
    }

    void answerHook(std::size_t index, bool ok) {
      Owed owed = takeAt(hooks, index);
      owed.done(ok);
      if (owed.runner != generation) {
        return;
      }
      if (owed.command) {
        slot = -1;
      } else {
        start();
      }
    }

    void callReturns(std::size_t index) {
      Result result = takeAt(results, index);
      result.run();
      if (result.runner != generation) {
        return;
      }
      if (!slotWorks) {
        refuse(slot);
        if (slotSkipsLock) {
          ++expectedAborts;
        }
      }
      slot = -1;
    }

    void check() {
      runPosted();
      TEST_CHECK(newWaits.empty() && newHooks.empty());
      TEST_CHECK(answered == expected);
      TEST_CHECK(arms == expectedArms && aborts == expectedAborts && grants == expectedGrants);
    }

    // Everything owed answers: the runner must then take the next request.
    void settle() {
      while (!lockedThen.empty() || !waits.empty() || !hooks.empty() || !results.empty()) {
        if (!lockedThen.empty()) {
          locked(0);
        } else if (!waits.empty()) {
          answerWait(0, false);
        } else if (!hooks.empty()) {
          answerHook(0, true);
        } else {
          callReturns(0);
        }
        check();
      }
      TEST_CHECK(slot == -1);
      request(Ask::UnlockedSuspend, true);
      TEST_CHECK(slot >= 0);
      check();
      callReturns(0);
      check();
    }
  };

  // Power requests, hooks, update waits, worker results and restarts of the runner in random order.
  void randomOrder() {
    ::setenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/nonexistent", 1);
    for (std::uint32_t seed = 1; seed <= 60; ++seed) {
      std::mt19937 rng(seed);
      PowerWorld world;
      world.restart();
      const auto any = [&rng](std::size_t size) { return static_cast<std::size_t>(rng()) % size; };
      for (int step = 0; step < 60; ++step) {
        switch (rng() % 16) {
        case 0:
        case 1:
        case 2:
        case 3:
          world.request(static_cast<Ask>(rng() % static_cast<std::uint32_t>(Ask::Count)), rng() % 4 != 0);
          break;
        case 4:
        case 5:
          if (!world.waits.empty()) {
            world.answerWait(any(world.waits.size()), rng() % 3 == 0);
          }
          break;
        case 6:
        case 7:
          if (!world.hooks.empty()) {
            world.answerHook(any(world.hooks.size()), (rng() & 1U) != 0);
          }
          break;
        case 8:
        case 9:
          if (!world.results.empty()) {
            world.callReturns(any(world.results.size()));
          }
          break;
        case 10:
          world.command();
          break;
        case 11:
          world.lockThenSuspend();
          break;
        case 12:
          if (!world.lockedThen.empty()) {
            world.locked(any(world.lockedThen.size()));
          }
          break;
        case 13:
          world.runner->authorizeEnd((rng() & 1U) != 0 ? "reboot" : "shutdown", [&world] { ++world.grants; });
          ++world.expectedGrants;
          break;
        case 14:
          world.holding = !world.holding;
          break;
        default:
          if (rng() % 4 == 0) {
            world.restart();
          } else {
            world.suspendWorks = rng() % 4 == 0;
            world.configure();
          }
          break;
        }
        world.check();
      }
      world.holding = false;
      world.settle();
    }
  }

} // namespace

TEST_MAIN(session_action_runner) {
  // First: it leaves no worker result behind, and the checks below do.
  randomOrder();
  const std::thread::id mainThread = std::this_thread::get_id();
  int rebootHooks = 0;
  int suspendArms = 0;
  bool armedOffMain = false;
  std::function<void(bool)> pendingDone;

  SessionActionHooks hooks;
  hooks.onReboot = [&](std::function<void(bool)> done) {
    ++rebootHooks;
    pendingDone = std::move(done);
  };
  hooks.onBeforeUnlockedSuspend = [&] {
    ++suspendArms;
    armedOffMain = armedOffMain || std::this_thread::get_id() != mainThread;
  };
  SessionActionRunner runner(unusedPlatform(), SessionLock{}, hooks); // this test never locks
  // Overrides keep the test away from logind: each power call launches `true`.
  runner.setPowerConfig({.suspend = "true", .reboot = "true"});

  // One power action at a time: a second request while the reboot hook runs is refused.
  runner.invoke(action("reboot"));
  runner.invoke(action("reboot"));
  // The idle sleep learns that it was refused, so it can be tried again.
  int refusedSleeps = 0;
  runner.requestSuspendWithoutLock([&] { ++refusedSleeps; });
  TEST_CHECK(runDeferredUntil([&] { return refusedSleeps == 1; }));
  TEST_CHECK(rebootHooks == 1);
  TEST_CHECK(suspendArms == 0);

  // After the call returns to the main loop, the runner takes the next request.
  std::exchange(pendingDone, {})(true);
  TEST_CHECK(runDeferredUntil([&] {
    runner.requestSuspendWithoutLock();
    return suspendArms == 1;
  }));
  TEST_CHECK(runDeferredUntil([&] {
    runner.invoke(action("reboot"));
    return rebootHooks == 2;
  }));
  std::exchange(pendingDone, {})(true);

  // Every other sleep leaves the lock to Lock Before Sleep: menus, power key, lock screen, launcher, session command.
  const std::function<void()> lockingSleeps[] = {
      [&] { runner.invoke(action("suspend")); },
      [&] { runner.invoke(action("suspend_then_hibernate")); },
      [&] { runner.requestSuspend(); },
  };
  const std::string mark = "/tmp/session-action-runner." + std::to_string(getpid()) + ".";
  for (std::size_t i = 0; i < std::size(lockingSleeps); ++i) {
    const std::string slept = mark + std::to_string(i);
    runner.setPowerConfig({.suspend = "touch " + slept, .suspendThenHibernate = "touch " + slept});
    // The runner refuses a sleep while the last call runs, so ask until this one got through.
    TEST_CHECK(runDeferredUntil([&] {
      lockingSleeps[i]();
      return std::filesystem::exists(slept);
    }));
    std::filesystem::remove(slept);
    TEST_CHECK(suspendArms == 1);
  }

  // A restart that the system update holds back ends here, so a sleep still runs meanwhile; whoever held it gets all it
  // needs to start it again.
  SessionAction waiting;
  std::function<void(bool)> waitDone;
  hooks.onWait = [&](const SessionAction& run, std::function<void(bool held)> done) {
    waiting = run;
    waitDone = std::move(done);
  };
  runner.setHooks(hooks);
  runner.setPowerConfig({.suspend = "true", .reboot = "true"});
  TEST_CHECK(runDeferredUntil([&] {
    runner.invoke(action("reboot"));
    return static_cast<bool>(waitDone);
  }));
  TEST_CHECK(waiting.action == "reboot");
  std::exchange(waitDone, {})(true);
  TEST_CHECK(rebootHooks == 2);
  runner.requestSuspendWithoutLock();
  TEST_CHECK(suspendArms == 2);
  // The sleep holds the power slot until its call returns.
  TEST_CHECK(runDeferredUntil([&] {
    runner.invoke({.action = "reboot", .command = "true"});
    return static_cast<bool>(waitDone);
  }));
  std::exchange(waitDone, {})(true);
  int ended = 0;
  runner.invoke({.action = "reboot", .command = "true"}, [&] { ++ended; });
  TEST_CHECK(waiting.command == "true");
  std::exchange(waitDone, {})(true);
  TEST_CHECK(ended == 1 && rebootHooks == 2);
  runner.invoke({.action = "reboot", .command = "true"});
  std::exchange(waitDone, {})(false);
  TEST_CHECK(rebootHooks == 3);

  // The lock-before-sleep skip is main-loop state: it is never armed from the worker thread.
  TEST_CHECK(!armedOffMain);
  return 0;
}
