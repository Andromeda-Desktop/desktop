#include "check.h"
#include "output/frame_schedule.h"

using andromeda::frameLacksWindow;
using andromeda::OutputFrameFollowup;
using andromeda::outputFrameFollowup;
using andromeda::TearingCommitRecovery;

ANDROMEDA_TEST(nestedBackendCanScheduleFrames) {
  CHECK_EQ(outputFrameFollowup(false, nullptr, false, true), OutputFrameFollowup::Schedule);
}

ANDROMEDA_TEST(activeNativeSessionCanScheduleFrames) {
  wlr_session session{};
  session.active = true;
  CHECK_EQ(outputFrameFollowup(false, &session, false, true), OutputFrameFollowup::Schedule);
}

ANDROMEDA_TEST(inactiveNativeSessionCannotScheduleFrames) {
  wlr_session session{};
  session.active = false;
  CHECK_EQ(outputFrameFollowup(false, &session, false, true), OutputFrameFollowup::None);
}

ANDROMEDA_TEST(stoppingCompositorCannotScheduleFrames) {
  wlr_session session{};
  session.active = true;
  CHECK_EQ(outputFrameFollowup(true, &session, false, true), OutputFrameFollowup::None);
}

ANDROMEDA_TEST(aCaptureNeverGetsAFrameWithoutAWindow) {
  CHECK(!frameLacksWindow(true, 0, false));
  CHECK(frameLacksWindow(true, 1, false)); // a screenshot asked while the frame was drawn
  CHECK(frameLacksWindow(true, 0, true));  // zoom, a mirror or a theme switch began then
  CHECK(!frameLacksWindow(false, 1, true)); // everything is in the buffer already
}

ANDROMEDA_TEST(failedCommitUsesDelayedRetry) {
  wlr_session session{};
  session.active = true;
  CHECK_EQ(outputFrameFollowup(false, &session, true, false), OutputFrameFollowup::RetryDelayed);
}

ANDROMEDA_TEST(failedAnimatedFrameDoesNotScheduleImmediately) {
  wlr_session session{};
  session.active = true;
  CHECK_EQ(outputFrameFollowup(false, &session, true, true), OutputFrameFollowup::RetryDelayed);
}

ANDROMEDA_TEST(idleSuccessfulFrameNeedsNoFollowup) {
  wlr_session session{};
  session.active = true;
  CHECK_EQ(outputFrameFollowup(false, &session, false, false), OutputFrameFollowup::None);
}

ANDROMEDA_TEST(failedTearingCommitForcesARegularRecoveryCommit) {
  TearingCommitRecovery recovery;

  CHECK(recovery.requestTearing(true));
  recovery.recordCommit(true, false);

  CHECK(recovery.regularCommitPending());
  CHECK(!recovery.requestTearing(true));
}

ANDROMEDA_TEST(failedRegularRecoveryStaysRegularUntilItSucceeds) {
  TearingCommitRecovery recovery;
  recovery.recordCommit(true, false);
  recovery.recordCommit(false, false);

  CHECK(recovery.regularCommitPending());
  CHECK(!recovery.requestTearing(true));

  recovery.recordCommit(false, true);
  CHECK(!recovery.regularCommitPending());
  CHECK(recovery.requestTearing(true));
}

ANDROMEDA_TEST(rejectedTearingTestKeepsFailedRegularFallbackOnTheRegularPath) {
  TearingCommitRecovery recovery;
  recovery.forceRegularCommit();
  recovery.recordCommit(false, false);

  CHECK(recovery.regularCommitPending());
  CHECK(!recovery.requestTearing(true));

  recovery.recordCommit(false, true);
  CHECK(recovery.requestTearing(true));
}

ANDROMEDA_TEST(ineligibleFramesNeverRequestTearing) {
  TearingCommitRecovery recovery;
  CHECK(!recovery.requestTearing(false));
  recovery.recordCommit(false, true);
  CHECK(!recovery.regularCommitPending());
}

ANDROMEDA_TEST(effectFrameDelayFollowsRefreshOrCapsAtMaxFps) {
  CHECK_EQ(andromeda::effectFrameDelayMs(0, 1000, 990), uint64_t{0});
  CHECK_EQ(andromeda::effectFrameDelayMs(60, 1000, 1000), uint64_t{17});
  CHECK_EQ(andromeda::effectFrameDelayMs(60, 1010, 1000), uint64_t{7});
  CHECK_EQ(andromeda::effectFrameDelayMs(60, 1100, 1000), uint64_t{1});
  CHECK_EQ(andromeda::effectFrameDelayMs(1, 1000, 1000), uint64_t{1000});
}

ANDROMEDA_TEST(effectFrameDelayWaitsAFullIntervalWhenTheLastFrameIsAhead) {
  CHECK_EQ(andromeda::effectFrameDelayMs(60, 990, 1000), uint64_t{17});
}

ANDROMEDA_TEST(effectFrameDelayNeverDropsBelowOneMillisecond) {
  CHECK_EQ(andromeda::effectFrameDelayMs(2000, 1000, 1000), uint64_t{1});
}

ANDROMEDA_TEST(theFirstFrameOfAMotionMovesByOneRefresh) {
  CHECK_EQ(andromeda::firstFrameStepMs(16'000'000, 144'000), 16.0);
  // Variable refresh reports no cadence of its own: the mode's rate stands in.
  CHECK_EQ(andromeda::firstFrameStepMs(0, 125'000), 8.0);
  CHECK_EQ(andromeda::firstFrameStepMs(0, 0), 0.0);
}

ANDROMEDA_TEST(anOutputThatDrewNothingGetsOneFrameEventPerRefresh) {
  constexpr uint64_t kRefresh = 16'000'000;
  constexpr uint64_t kPresent = 1'000'000'000;
  // A rest longer than a refresh: the motion starts at once.
  CHECK_EQ(andromeda::tickDelayNs(kPresent + 5 * kRefresh, kPresent, kPresent, kRefresh), uint64_t{0});
  // The frame event 1 ms after a vblank drew nothing: the next one is due at the next vblank.
  const uint64_t frame = kPresent + 3 * kRefresh + 1'000'000;
  CHECK_EQ(andromeda::tickDelayNs(frame + 1'000'000, frame, kPresent, kRefresh), kRefresh - 2'000'000);
  // No known vblank: a refresh after the last frame event.
  CHECK_EQ(andromeda::tickDelayNs(frame + 1'000'000, frame, 0, kRefresh), kRefresh - 1'000'000);
}

ANDROMEDA_TEST(frameCallbacksGoOutOncePerRefresh) {
  constexpr uint64_t kRefresh = 16'671'112;
  constexpr uint64_t kVblank = 1'000'000'000;
  // The first round, and the round of the next refresh.
  CHECK(andromeda::frameDoneRoundDue(kVblank, 0, kRefresh));
  CHECK(andromeda::frameDoneRoundDue(kVblank + kRefresh, kVblank, kRefresh));
  // A second frame in the same refresh.
  CHECK(!andromeda::frameDoneRoundDue(kVblank, kVblank, kRefresh));
  // A round went out for a predicted start, then the flip reports the same refresh 100 us later, or a little earlier.
  CHECK(!andromeda::frameDoneRoundDue(kVblank + 100'000, kVblank, kRefresh));
  CHECK(!andromeda::frameDoneRoundDue(kVblank - 100'000, kVblank, kRefresh));
  // A mode with half the refresh: its next refresh is a new one.
  CHECK(andromeda::frameDoneRoundDue(kVblank + kRefresh / 2, kVblank, kRefresh / 2));
  // After a pause, and without a fixed refresh rate, every frame sends.
  CHECK(andromeda::frameDoneRoundDue(kVblank + 600 * kRefresh, kVblank, kRefresh));
  CHECK(andromeda::frameDoneRoundDue(0, kVblank, 0));
  CHECK(andromeda::frameDoneRoundDue(kVblank, kVblank, 0));
}

ANDROMEDA_TEST(aTearingFrameSendsItsRoundAndCountsForItsRefresh) {
  constexpr uint64_t kRefresh = 16'671'112;
  constexpr uint64_t kVblank = 1'000'000'000;
  andromeda::FrameDoneRounds rounds;
  CHECK(rounds.send(kVblank, kRefresh, false));
  // Flips that tear move the last presentation a few milliseconds each: every such frame sends.
  CHECK(rounds.send(kVblank + 5'000'000, kRefresh, true));
  CHECK(rounds.send(kVblank + 10'000'000, kRefresh, true));
  // The flip of the last one did not tear after all, or the next frame is a regular one in the same refresh.
  CHECK(!rounds.send(kVblank + 10'000'000, kRefresh, false));
  CHECK(!rounds.send(kVblank + 12'000'000, kRefresh, false));
  CHECK(rounds.send(kVblank + 10'000'000 + kRefresh, kRefresh, false));
  // A regular frame's round, then a frame that asks to tear in the same refresh.
  CHECK(rounds.send(kVblank + 10'000'000 + kRefresh, kRefresh, true));
}

ANDROMEDA_TEST(twoClientsAtHalfRateNeverShareARefresh) {
  constexpr uint64_t kRefresh = 16'666'667;
  constexpr uint64_t kStart = 1'000'000'000;
  andromeda::HalfRateTurns first;
  andromeda::HalfRateTurns second{.on = true};
  for (uint64_t refresh = 0; refresh < 6; ++refresh) {
    int firstTurns = 0;
    int secondTurns = 0;
    // A frame reports itself twice, and a second frame follows it 70 us later.
    const uint64_t start = kStart + refresh * kRefresh;
    for (const uint64_t frame : {start, start, start + 70'000, start + 70'000}) {
      firstTurns += first.take(frame, kRefresh) ? 1 : 0;
      secondTurns += second.take(frame, kRefresh) ? 1 : 0;
    }
    CHECK((firstTurns > 0) != (secondTurns > 0));
    CHECK((firstTurns > 0) == (refresh % 2 == 0));
  }
}

ANDROMEDA_TEST(aFrameThatStartsLateCostsTheNextTurnNothing) {
  constexpr uint64_t kRefresh = 16'666'667;
  constexpr uint64_t kPresent = 1'000'000'000;
  andromeda::HalfRateTurns turns;
  // One refresh's frame starts 12 ms in, the next one's 1 ms in: 5.7 ms apart, and still two refreshes.
  for (uint64_t refresh = 0; refresh < 6; ++refresh) {
    const uint64_t frame = kPresent + refresh * kRefresh + (refresh % 2 == 0 ? 12'000'000 : 1'000'000);
    CHECK(turns.take(andromeda::latestVblankNs(frame, kPresent, kRefresh), kRefresh) == (refresh % 2 == 0));
  }
}

ANDROMEDA_TEST(aTimedUpdateMakesTheRefreshItAsksForAndNoneBefore) {
  constexpr uint64_t kRefresh = 16'671'112;
  constexpr uint64_t kPresent = 1'000'000'000;
  constexpr uint64_t kVblank = kPresent + 3 * kRefresh;
  constexpr uint64_t kStale = 100'000'000;
  const auto frameFor = [](uint64_t target) {
    return andromeda::frameForTargetNs(target, kPresent + 1'000'000, kPresent, kRefresh, kStale, 0);
  };
  // Half a millisecond before the vblank it wants, as Mesa asks, exactly on it, or a little off by the report.
  for (const uint64_t target : {kVblank - 500'000, kVblank - 5'000, kVblank, kVblank + 5'000}) {
    CHECK_EQ(frameFor(target), kVblank - kRefresh);
  }
  CHECK_EQ(frameFor(kVblank + 500'000), kVblank);
  CHECK(frameFor(kPresent - 500'000) <= kPresent);
}

ANDROMEDA_TEST(aTimedUpdateAppliesOnceTheFrameBeforeItsOwnIsHandedOver) {
  constexpr uint64_t kRefresh = 16'671'112;
  constexpr uint64_t kPresent = 1'000'000'000;
  constexpr uint64_t kFlip = kPresent + kRefresh;
  constexpr uint64_t kStale = 100'000'000;
  constexpr uint64_t kNow = kPresent + 4'000'000;
  const auto frameFor = [](uint64_t target, uint64_t now, uint64_t flip) {
    return andromeda::frameForTargetNs(target, now, kPresent, kRefresh, kStale, flip);
  };
  constexpr uint64_t kAfterFlip = kFlip + kRefresh - 500'000;
  CHECK(frameFor(kAfterFlip, kNow, kFlip) <= kNow);
  // Without a frame on its way the next one takes the flip's vblank, a refresh too early.
  CHECK_EQ(frameFor(kAfterFlip, kNow, 0), kFlip);
  // One for a later refresh still waits, and so does any once the flip's vblank has passed.
  CHECK_EQ(frameFor(kAfterFlip + kRefresh, kNow, kFlip), kFlip + kRefresh);
  CHECK_EQ(frameFor(kAfterFlip + kRefresh, kFlip + 1'000, kFlip), kFlip + kRefresh);
}

ANDROMEDA_TEST(aTimedUpdateWaitsForItsTimeWhereNoRefreshIsPredicted) {
  constexpr uint64_t kTarget = 2'000'000'000;
  constexpr uint64_t kNow = 1'990'000'000;
  constexpr uint64_t kRefresh = 16'666'667;
  constexpr uint64_t kStale = 100'000'000;
  CHECK_EQ(andromeda::frameForTargetNs(kTarget, kNow, 0, kRefresh, kStale, 0), kTarget);
  CHECK_EQ(andromeda::frameForTargetNs(kTarget, kNow, kNow, 0, kStale, 0), kTarget);
  // The last refresh is a rest ago: its cadence may have drifted, and the frame must not show early.
  CHECK_EQ(andromeda::frameForTargetNs(kTarget, kNow, kNow - kStale - 1, kRefresh, kStale, 0), kTarget);
}

int main() { return RUN_TESTS(); }
