#include "view/deferred_activation.h"

#include "check.h"

using andromeda::ActivationContext;
using andromeda::DeferredActivation;
using andromeda::DeferredActivationKind;
using andromeda::MapFocus;
using andromeda::mapFocus;

namespace {
  constexpr ActivationContext kBeforeLock{.lockEpoch = 0, .unlocked = true};
  constexpr ActivationContext kWhileLocked{.lockEpoch = 1, .unlocked = false};
  // The second edge also retires grants issued by synchronous handlers during lock entry.
  constexpr ActivationContext kLockEntry{.lockEpoch = 1, .unlocked = true};
  constexpr ActivationContext kAfterUnlock{.lockEpoch = 2, .unlocked = true};
}

ANDROMEDA_TEST(trustedFirstMapDoesNotFocusAfterLockRoundTrip) {
  DeferredActivation pending;
  pending.offer(kBeforeLock, kBeforeLock, true);
  const auto decision = pending.take(kAfterUnlock);
  CHECK(decision == DeferredActivationKind::Retired);
  CHECK(mapFocus(decision, true, true) == MapFocus::Background);
  CHECK(pending.take(kAfterUnlock) == DeferredActivationKind::None);
}

ANDROMEDA_TEST(lateTrustedTokenAndLockedXwaylandRequestCannotBecomeStartupFocus) {
  for (const auto issued : {kBeforeLock, kWhileLocked, kLockEntry}) {
    for (const bool trusted : {false, true}) {
      DeferredActivation pending;
      pending.offer(issued, kAfterUnlock, trusted);
      const auto decision = pending.take(kAfterUnlock);
      CHECK(decision == DeferredActivationKind::Retired);
      CHECK(mapFocus(decision, true, true) == MapFocus::Background);
    }
  }
}

ANDROMEDA_TEST(currentRequestBeatsRetiredWorkInEitherOrder) {
  for (const bool currentFirst : {false, true}) {
    DeferredActivation pending;
    if (currentFirst) {
      pending.offer(kAfterUnlock, kAfterUnlock, false);
      pending.offer(kBeforeLock, kAfterUnlock, true);
    } else {
      pending.offer(kBeforeLock, kBeforeLock, true);
      pending.offer(kAfterUnlock, kAfterUnlock, false);
    }
    const auto decision = pending.take(kAfterUnlock);
    CHECK(decision == DeferredActivationKind::Untrusted);
    CHECK(mapFocus(decision, true, false) == MapFocus::Activation);
    CHECK(mapFocus(decision, false, true) == MapFocus::Startup);
  }
}

ANDROMEDA_TEST(sameEpochTrustedPriorityAndOrdinaryStartupPolicyAreUnchanged) {
  for (const bool trustedFirst : {false, true}) {
    DeferredActivation pending;
    pending.offer(kAfterUnlock, kAfterUnlock, trustedFirst);
    pending.offer(kAfterUnlock, kAfterUnlock, !trustedFirst);
    const auto decision = pending.take(kAfterUnlock);
    CHECK(decision == DeferredActivationKind::Trusted);
    CHECK(mapFocus(decision, true, true) == MapFocus::Activation);
    CHECK(mapFocus(decision, false, true) == MapFocus::Background);
  }
  CHECK(mapFocus(DeferredActivationKind::None, true, true) == MapFocus::Startup);
  CHECK(mapFocus(DeferredActivationKind::None, true, false) == MapFocus::Background);
}

ANDROMEDA_TEST(coldMapWhileLockedConsumesIntentWithoutReplayingIt) {
  for (const auto issued : {kBeforeLock, kWhileLocked}) {
    DeferredActivation pending;
    pending.offer(issued, kWhileLocked, false);
    CHECK(pending.take(kWhileLocked) == DeferredActivationKind::Retired);
    CHECK(pending.take(kAfterUnlock) == DeferredActivationKind::None);
  }
}

int main() { return RUN_TESTS(); }
