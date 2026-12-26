#include "shell/session/session_action_runner.h"
#include "tests/test_check.h"
#include "tests/test_deferred.h"

#include <filesystem>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

  // The runner keeps these references for logout and lock only, which this test never runs.
  CompositorPlatform& unusedPlatform() {
    static int storage = 0;
    return *reinterpret_cast<CompositorPlatform*>(&storage);
  }
  LockScreen& unusedLockScreen() {
    static int storage = 0;
    return *reinterpret_cast<LockScreen*>(&storage);
  }

  SessionPanelActionConfig action(const char* name) { return {.action = name}; }

} // namespace

int main() {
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
  SessionActionRunner runner(unusedPlatform(), unusedLockScreen(), hooks);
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

  // The lock-before-sleep skip is main-loop state: it is never armed from the worker thread.
  TEST_CHECK(!armedOffMain);
  return 0;
}
