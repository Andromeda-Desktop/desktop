#include "shell/lockscreen/lock_lifecycle.h"
#include "tests/test_check.h"

#include <algorithm>
#include <random>

namespace {

  using Phase = LockLifecycle::Phase;
  using Event = LockLifecycle::Event;
  using Wire = LockLifecycle::Wire;
  using Relock = LockLifecycle::Relock;

  // The compositor side of one ext_session_lock_v1 object, with wlroots' legality rules.
  struct Compositor {
    bool alive = false;
    bool lockedSent = false;
    bool finishedSent = false;

    void check(Wire wire) const {
      if (wire == Wire::Destroy) {
        TEST_CHECK(alive && finishedSent);
      } else if (wire == Wire::UnlockAndDestroy) {
        TEST_CHECK(alive && (lockedSent || finishedSent));
      }
    }
  };

  void testRandomSequencesKeepProtocolLegal() {
    std::mt19937 rng(0x10cc);
    for (int run = 0; run < 2000; ++run) {
      LockLifecycle machine;
      Compositor compositor;
      for (int step = 0; step < 40; ++step) {
        const bool wasActive = machine.active();
        const auto pick = std::uniform_int_distribution<int>(0, 9)(rng);
        LockLifecycle::Step result;
        if (pick == 8) {
          const auto kind = static_cast<Relock>(std::uniform_int_distribution<int>(1, 4)(rng));
          const auto before = machine.queuedRelock();
          (void)machine.queueRelock({.reason = kind});
          // A queued relock never loses strength: a phone or sleep request keeps its no-grace promise.
          if (machine.tearingDown()) {
            TEST_CHECK(machine.queuedRelock() == std::max(before, kind));
          }
          continue;
        }
        if (pick == 9) {
          continue;
        }
        const auto event = static_cast<Event>(pick);
        if (event == Event::Locked && (!compositor.alive || compositor.lockedSent || compositor.finishedSent)) {
          continue;
        }
        if (event == Event::Finished && (!compositor.alive || compositor.finishedSent)) {
          continue;
        }
        if (event == Event::Locked) {
          compositor.lockedSent = true;
        } else if (event == Event::Finished) {
          compositor.finishedSent = true;
        }
        const auto queued = machine.queuedRelock();
        const auto reasonBefore = machine.reason();
        result = event == Event::Start || event == Event::Defer ? machine.on(event, static_cast<Relock>(1 + (rng() % 3)))
                                                                : machine.on(event);
        // A running lock never weakens: a phone lock stays password-only until it ends.
        if (machine.phase() != Phase::Idle) {
          TEST_CHECK(machine.reason() >= reasonBefore && machine.reason() != Relock::None);
        }
        if (result.accepted && event == Event::Requested) {
          compositor = Compositor{.alive = true};
        }
        compositor.check(result.wire);
        if (wasActive && machine.phase() == Phase::Idle) {
          TEST_CHECK(result.wire != Wire::None);
          compositor = {};
          // The relock outlives the teardown hooks, so they still see a lock ahead (sleep delay, post-lock action).
          TEST_CHECK(machine.lockAhead() == (queued != Relock::None));
          TEST_CHECK(machine.takeQueued().reason == queued);
        }
        TEST_CHECK(machine.active() == compositor.alive);
        TEST_CHECK(!machine.locked() || compositor.lockedSent);
        TEST_CHECK(machine.phase() != Phase::Idle || machine.queuedRelock() == Relock::None);
        TEST_CHECK(machine.phase() != Phase::Idle || machine.reason() == Relock::None);
        // A teardown without a queued relock reports no lock ahead, so a lock request queues one.
        if (machine.phase() == Phase::Unlocking || machine.phase() == Phase::Cancelling) {
          TEST_CHECK(machine.lockAhead() == (machine.queuedRelock() != Relock::None));
        }
        if (event == Event::Locked || event == Event::Finished) {
          TEST_CHECK(result.accepted);
        }
      }
      // The owner dies in any phase: no request goes out, so a locked session stays locked.
      TEST_CHECK(machine.on(Event::Abandon).wire == Wire::None);
      TEST_CHECK(machine.phase() == Phase::Idle && !machine.lockAhead());
    }
  }

  void testUnlockWhilePendingWaitsForTheAnswer() {
    LockLifecycle machine;
    (void)machine.on(Event::Start);
    (void)machine.on(Event::Requested);
    const auto unlock = machine.on(Event::Unlock);
    TEST_CHECK(unlock.accepted && unlock.wire == Wire::None);
    TEST_CHECK(machine.phase() == Phase::Cancelling);
    TEST_CHECK(machine.on(Event::Locked).wire == Wire::UnlockAndDestroy);
    TEST_CHECK(machine.phase() == Phase::Idle);
  }

  void testRelockQueuedDuringUnlockSurvivesFinished() {
    LockLifecycle machine;
    (void)machine.on(Event::Start);
    (void)machine.on(Event::Requested);
    (void)machine.on(Event::Locked);
    (void)machine.on(Event::Unlock);
    TEST_CHECK(!machine.lockAhead());
    TEST_CHECK(machine.queueRelock({.reason = Relock::Phone}));
    TEST_CHECK(machine.lockAhead());
    (void)machine.on(Event::Finished);
    TEST_CHECK(machine.lockAhead());
    TEST_CHECK(machine.takeQueued().reason == Relock::Phone);
    TEST_CHECK(machine.queuedRelock() == Relock::None && !machine.lockAhead());
  }

  // logind Lock during the unlock animation queues Plain; a later phone lock (password only) or a sleep or
  // switch lock (no grace) must replace it, and a later Plain must not weaken them.
  void testStrongerRelockReplacesQueuedPlain() {
    LockLifecycle machine;
    (void)machine.on(Event::Start);
    (void)machine.on(Event::Requested);
    (void)machine.on(Event::Locked);
    (void)machine.on(Event::Unlock);
    TEST_CHECK(machine.queueRelock({.reason = Relock::Plain}));
    TEST_CHECK(machine.queueRelock({.reason = Relock::Switch}));
    TEST_CHECK(machine.queuedRelock() == Relock::Switch);
    TEST_CHECK(machine.queueRelock({.reason = Relock::Sleep}));
    TEST_CHECK(machine.queuedRelock() == Relock::Sleep);
    TEST_CHECK(machine.queueRelock({.reason = Relock::Phone}));
    TEST_CHECK(machine.queueRelock({.reason = Relock::Sleep}));
    TEST_CHECK(machine.queueRelock({.reason = Relock::Plain}));
    TEST_CHECK(machine.queuedRelock() == Relock::Phone);
  }

  // A compositor relock queued behind a teardown stays a relock when a stronger plain request joins it, so turning
  // the lock screen off cannot release the secure blank it replaces.
  void testQueuedRelockKeepsItsModeWhenAStrongerRequestJoins() {
    LockLifecycle machine;
    (void)machine.on(Event::Start);
    (void)machine.on(Event::Requested);
    (void)machine.on(Event::Locked);
    (void)machine.on(Event::Unlock);
    TEST_CHECK(machine.queueRelock({.reason = Relock::Plain, .relock = true}));
    TEST_CHECK(machine.queueRelock({.reason = Relock::Sleep}));
    (void)machine.on(Event::UnlockDone);
    const LockLifecycle::Request queued = machine.takeQueued();
    TEST_CHECK(queued.reason == Relock::Sleep && queued.relock);
    TEST_CHECK(machine.takeQueued().reason == Relock::None && !machine.lockAhead());
  }

  // A relock that arrives while a lock already starts or runs makes that lock a relock.
  void testRelockJoiningARunningLockMakesItARelock() {
    LockLifecycle machine;
    (void)machine.begin(Event::Start, {.reason = Relock::Plain}, 1000);
    TEST_CHECK(!machine.relockMode());
    TEST_CHECK(machine.graceOpenedAt().has_value());
    machine.resume({.reason = Relock::Plain, .relock = true});
    TEST_CHECK(machine.relockMode());
    TEST_CHECK(!machine.graceOpenedAt().has_value());
  }

  // A relock holds no passwordless window, also when a plain request already opened one for the lock it joins.
  void testRelockStartsWithGraceRevoked() {
    LockLifecycle plain;
    (void)plain.begin(Event::Start, {.reason = Relock::Plain}, 1000);
    TEST_CHECK(plain.graceOpenedAt() == std::optional<std::int64_t>{1000});

    LockLifecycle relock;
    (void)relock.begin(Event::Start, {.reason = Relock::Plain, .relock = true}, 1000);
    TEST_CHECK(relock.relockMode() && !relock.graceOpenedAt().has_value());
    TEST_CHECK(relock.request().grace == LockLifecycle::Grace::Revoked);

    LockLifecycle deferred;
    (void)deferred.begin(Event::Defer, {.reason = Relock::Plain}, 1000);
    (void)deferred.begin(Event::Start, {.reason = Relock::Plain, .relock = true}, 2000);
    TEST_CHECK(deferred.relockMode() && !deferred.graceOpenedAt().has_value());
  }

  // The compositor refuses a phone lock: the next plain lock offers grace and biometrics again.
  void testFinishedPhoneLockLeavesNoReason() {
    LockLifecycle machine;
    (void)machine.on(Event::Start, Relock::Phone);
    (void)machine.on(Event::Requested);
    TEST_CHECK(machine.reason() == Relock::Phone);
    (void)machine.on(Event::Finished);
    TEST_CHECK(machine.reason() == Relock::None);
    (void)machine.on(Event::Start, Relock::Plain);
    TEST_CHECK(machine.reason() == Relock::Plain);
  }

  void testAbandonWhileLockedNeverUnlocks() {
    LockLifecycle machine;
    (void)machine.on(Event::Start);
    (void)machine.on(Event::Requested);
    (void)machine.on(Event::Locked);
    TEST_CHECK(machine.on(Event::Abandon).wire == Wire::None);
  }

  // A lock that waits for an output and then resumes, the way LockScreen::onOutputChange takes it up again.
  LockLifecycle::Request resumeDeferred(LockLifecycle& machine) {
    const LockLifecycle::Request request = machine.request();
    (void)machine.on(Event::Fail);
    (void)machine.on(Event::Start, request.reason);
    machine.resume(request);
    return request;
  }

  // Sleep revokes the grace of a deferred lock; the output that later lets it start does not open a new window.
  void testGraceRevokedWhileDeferredStaysRevoked() {
    LockLifecycle machine;
    (void)machine.on(Event::Defer, Relock::Plain);
    machine.openGrace(1000);
    TEST_CHECK(machine.graceOpenedAt() == std::optional<std::int64_t>{1000});
    machine.revokeGrace();
    (void)resumeDeferred(machine);
    machine.openGrace(9000);
    TEST_CHECK(!machine.graceOpenedAt().has_value());
    (void)machine.on(Event::Requested);
    (void)machine.on(Event::Locked);
    TEST_CHECK(!machine.graceOpenedAt().has_value());
  }

  // An open grace keeps the time of the request, not the time an output appeared.
  void testGraceOfADeferredLockCountsFromTheRequest() {
    LockLifecycle machine;
    (void)machine.on(Event::Defer, Relock::Plain);
    machine.openGrace(1000);
    (void)resumeDeferred(machine);
    machine.openGrace(9000);
    TEST_CHECK(machine.graceOpenedAt() == std::optional<std::int64_t>{1000});
  }

  // A relock stays a relock through a deferral, and the lock's end clears every request fact.
  void testRelockModeSurvivesDeferralAndEndsWithTheLock() {
    LockLifecycle machine;
    (void)machine.on(Event::Defer, Relock::Plain);
    machine.resume({.reason = Relock::Plain, .relock = true});
    machine.openGrace(1000);
    (void)resumeDeferred(machine);
    TEST_CHECK(machine.relockMode());
    (void)machine.on(Event::Requested);
    (void)machine.on(Event::Locked);
    machine.revokeGrace();
    (void)machine.on(Event::Unlock);
    (void)machine.on(Event::UnlockDone);
    TEST_CHECK(!machine.relockMode());
    TEST_CHECK(machine.request().grace == LockLifecycle::Grace::None);
    machine.openGrace(5000);
    TEST_CHECK(!machine.graceOpenedAt().has_value());
    (void)machine.on(Event::Start, Relock::Plain);
    machine.openGrace(5000);
    TEST_CHECK(machine.graceOpenedAt() == std::optional<std::int64_t>{5000});
  }

} // namespace

int main() {
  testRandomSequencesKeepProtocolLegal();
  testUnlockWhilePendingWaitsForTheAnswer();
  testRelockQueuedDuringUnlockSurvivesFinished();
  testStrongerRelockReplacesQueuedPlain();
  testQueuedRelockKeepsItsModeWhenAStrongerRequestJoins();
  testRelockJoiningARunningLockMakesItARelock();
  testRelockStartsWithGraceRevoked();
  testFinishedPhoneLockLeavesNoReason();
  testAbandonWhileLockedNeverUnlocks();
  testGraceRevokedWhileDeferredStaysRevoked();
  testGraceOfADeferredLockCountsFromTheRequest();
  testRelockModeSurvivesDeferralAndEndsWithTheLock();
  return 0;
}
