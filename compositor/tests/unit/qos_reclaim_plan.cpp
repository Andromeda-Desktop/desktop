#include "qos/reclaim_plan.h"

#include "check.h"

#include <algorithm>
#include <array>
#include <map>
#include <random>
#include <string>

using namespace andromeda::qos;

namespace {

  constexpr std::uint64_t kMiB = 1ULL << 20;
  constexpr std::uint64_t kHour = 60ULL * 60 * 1000;
  const std::array<std::string, 3> kUnits{"app-a.scope", "app-b.scope", "app-c.scope"};

  template <typename T> bool is(const ReclaimMode& mode) { return std::holds_alternative<T>(mode); }

  // The test's own reading of docs/qos.md §5, not the planner's code.
  bool shouldReclaim(Tier tier, bool hidden, bool frozen, bool thawIntent) {
    if (!hidden || thawIntent) {
      return false;
    }
    return frozen || tier == Tier::HiddenLong;
  }

  // The scope as the actuator sees it: the job it has posted to its worker, if any.
  enum class Job { None, Sampling, Running, Stale };

  struct Scope {
    bool eligible = false;
    Tier tier = Tier::Focus; // the policy's, not a hold's
    bool hidden = false;
    bool frozen = false;
    bool thawIntent = false;
    bool passedThisFreeze = false; // a pass started during the current unbroken frozen period
    Job job = Job::None;
    std::uint64_t refaultCounter = 0;
    std::uint64_t bytesAsked = 0;
    bool staleRan = false; // the job out for a scope that left is a pass, not a sample
    // Mirrors of what the plan must remember between passes.
    std::optional<std::uint64_t> lastRefault;
    std::uint64_t lastReclaimed = 0;
    std::optional<std::uint64_t> lastEnd;
    unsigned level = 0;
  };

  struct Sim {
    explicit Sim(std::uint64_t base, std::mt19937& generator)
        : baseMs(base), plan(ReclaimConfig{.baseIntervalMs = base}), rng(generator) {}

    std::uint64_t baseMs;
    ReclaimPlan plan;
    std::mt19937& rng;
    std::uint64_t now = 1'000'000;
    bool battery = false;     // the machine
    bool seenBattery = false; // what the plan was last told
    std::map<std::string, Scope> scopes;

    std::uint64_t pick(std::uint64_t below) { return std::uniform_int_distribution<std::uint64_t>(0, below - 1)(rng); }
    std::uint64_t base() const { return baseMs * (seenBattery ? 2 : 1); }
    std::uint64_t interval(unsigned level) const { return std::min(base() << level, std::max(base(), kHour)); }

    void observe(const std::string& unit) {
      Scope& scope = scopes[unit];
      const auto tier = static_cast<Tier>(pick(4));
      const bool hidden = pick(4) != 0;
      const bool frozen = pick(3) == 0;
      const bool thawIntent = pick(5) == 0;
      const auto before = plan.view(unit);
      const bool wasIdle = !before || is<ReclaimIdle>(before->mode) || (is<ReclaimSpent>(before->mode) && !frozen);
      seenBattery = battery;
      const bool cancelled =
          plan.observe(unit, {.tier = tier, .hidden = hidden, .frozen = frozen, .thawIntent = thawIntent}, battery, now);
      scope.tier = tier;
      scope.hidden = hidden;
      scope.frozen = frozen;
      scope.thawIntent = thawIntent;
      if (!frozen) {
        scope.passedThisFreeze = false;
      }
      scope.eligible = shouldReclaim(tier, hidden, frozen, thawIntent);
      const bool live = scope.job == Job::Sampling || scope.job == Job::Running;
      CHECK_EQ(cancelled, live && !scope.eligible);
      if (cancelled) {
        scope.staleRan = scope.job == Job::Running;
        scope.job = Job::Stale;
      }
      const auto after = plan.view(unit);
      if (scope.eligible && wasIdle) {
        const bool stillOut = scope.job == Job::Stale;
        if (!stillOut) {
          CHECK(after && is<ReclaimWaiting>(after->mode));
          if (after && is<ReclaimWaiting>(after->mode)) {
            const std::uint64_t due = std::get<ReclaimWaiting>(after->mode).dueMs;
            const std::uint64_t waited = scope.lastEnd ? *scope.lastEnd + interval(scope.level) : 0;
            CHECK_EQ(due, std::max(now, waited));
          }
        }
      }
    }

    void take() {
      for (const std::string& unit : plan.take(now)) {
        Scope& scope = scopes[unit];
        CHECK(scope.eligible);
        CHECK(scope.hidden);
        CHECK(!scope.thawIntent);
        CHECK(scope.tier == Tier::HiddenLong || scope.frozen);
        CHECK(scope.job == Job::None);
        // No pass starts inside the interval after the end of any pass that started, a cancelled one included.
        if (scope.lastEnd) {
          CHECK(now >= *scope.lastEnd + baseMs);
        }
        if (scope.frozen) {
          CHECK(!scope.passedThisFreeze);
          scope.passedThisFreeze = true;
        }
        scope.job = Job::Sampling;
      }
    }

    // What a scope must be in once a pass or a skipped sample ended.
    void checkAfterPass(const std::string& unit, const Scope& scope) {
      const auto view = plan.view(unit);
      CHECK(view.has_value());
      if (!view) {
        return;
      }
      if (scope.frozen) {
        CHECK(is<ReclaimSpent>(view->mode));
        return;
      }
      CHECK(is<ReclaimWaiting>(view->mode));
      if (is<ReclaimWaiting>(view->mode)) {
        const std::uint64_t due = std::get<ReclaimWaiting>(view->mode).dueMs;
        CHECK_EQ(due, now + interval(scope.level));
        CHECK(due - now >= base());
        CHECK(due - now <= std::max(base(), kHour));
      }
    }

    // What a scope must be in once the job of a scope that left (or was forgotten) came back.
    void checkAfterStaleJob(const std::string& unit, const Scope& planned, const std::optional<ReclaimView>& before) {
      const auto view = plan.view(unit);
      if (before && is<ReclaimDraining>(before->mode)) {
        CHECK(view && (planned.frozen ? is<ReclaimSpent>(view->mode) : is<ReclaimIdle>(view->mode)));
      } else {
        CHECK(!view);
      }
    }

    void completeSample(const std::string& unit) {
      Scope& scope = scopes[unit];
      if (pick(12) == 0 && scope.job == Job::Stale && !scope.staleRan) {
        const auto beforeSample = plan.view(unit);
        plan.finished(unit, {.end = ReclaimEnd::Failed, .reclaimedBytes = 0}, now);
        scope.job = Job::None;
        checkAfterStaleJob(unit, scope, beforeSample);
        return;
      }
      if (pick(12) == 0 && scope.job == Job::Sampling) {
        const bool missing = pick(2) == 0;
        plan.finished(unit, {.end = missing ? ReclaimEnd::Missing : ReclaimEnd::Failed, .reclaimedBytes = 0}, now);
        scope.job = Job::None;
        if (missing) {
          const auto view = plan.view(unit);
          CHECK(view && is<ReclaimGone>(view->mode));
        } else {
          checkAfterPass(unit, scope);
        }
        return;
      }
      static constexpr std::array<std::uint64_t, 9> kPercent{0, 1, 2, 3, 5, 10, 11, 30, 100};
      static constexpr std::array<std::uint64_t, 7> kCurrent{0, 10 * kMiB, 63 * kMiB, 64 * kMiB, 65 * kMiB, 200 * kMiB, 4096 * kMiB};
      // A cgroup counter only grows; an occasional drop is a unit that came back under the same name.
      const std::uint64_t grow = scope.lastReclaimed / 100 * kPercent[pick(kPercent.size())] + pick(3);
      scope.refaultCounter = pick(40) == 0 ? scope.refaultCounter / 2 : scope.refaultCounter + grow;
      const ReclaimSample sample{.currentBytes = kCurrent[pick(kCurrent.size())], .refaultBytes = scope.refaultCounter};
      const auto beforeSample = plan.view(unit);
      const auto bytes = plan.sampled(unit, sample, now);
      if (scope.job == Job::Stale) {
        CHECK(!bytes);
        scope.job = Job::None;
        checkAfterStaleJob(unit, scope, beforeSample);
        return;
      }
      CHECK(scope.eligible);
      // A scope too small for a pass is sampled and rescheduled, nothing more: no weighing, baseline or cooldown.
      if (sample.currentBytes < 64 * kMiB) {
        CHECK(!bytes);
        scope.job = Job::None;
        checkAfterPass(unit, scope);
        return;
      }
      // The level moves only here, after a pass that was given bytes.
      if (scope.lastRefault && scope.lastReclaimed > 0) {
        const std::uint64_t refaulted = sample.refaultBytes > *scope.lastRefault ? sample.refaultBytes - *scope.lastRefault : 0;
        const unsigned before = scope.level;
        if (refaulted * 10 > scope.lastReclaimed) {
          scope.level = std::min(scope.level + 1, kReclaimMaxLevel);
        } else if (refaulted * 50 <= scope.lastReclaimed) {
          scope.level = 0;
        }
        CHECK(scope.level <= before + 1);
      }
      scope.lastRefault = sample.refaultBytes;
      const auto view = plan.view(unit);
      CHECK(view && view->level == scope.level);
      CHECK(bytes.has_value());
      if (bytes) {
        CHECK(*bytes >= 16 * kMiB);
        const std::uint64_t want = std::max(16 * kMiB, (sample.currentBytes / 4) >> scope.level);
        CHECK_EQ(*bytes, want);
        scope.bytesAsked = *bytes;
      }
      scope.job = Job::Running;
    }

    void completePass(const std::string& unit) {
      Scope& scope = scopes[unit];
      static constexpr std::array kEnds{
          ReclaimEnd::Done, ReclaimEnd::NothingCold, ReclaimEnd::Failed, ReclaimEnd::Missing, ReclaimEnd::Cancelled};
      const bool stale = scope.job == Job::Stale;
      const ReclaimEnd end = kEnds[pick(kEnds.size())];
      // The chunks the kernel accepted before the end: nothing when the first one met EAGAIN, often a part otherwise.
      const std::uint64_t reclaimed = end == ReclaimEnd::NothingCold || pick(4) == 0 ? 0 : pick(scope.bytesAsked + 1);
      const auto beforePass = plan.view(unit);
      plan.finished(unit, {.end = end, .reclaimedBytes = reclaimed}, now);
      const bool started = !stale || (scope.staleRan && beforePass && is<ReclaimDraining>(beforePass->mode));
      scope.job = Job::None;
      if (started) {
        scope.lastReclaimed = reclaimed;
        scope.lastEnd = now;
      }
      if (stale) {
        checkAfterStaleJob(unit, scope, beforePass);
        return;
      }
      if (end == ReclaimEnd::Missing) {
        const auto view = plan.view(unit);
        CHECK(view && is<ReclaimGone>(view->mode));
        return;
      }
      if (end == ReclaimEnd::Cancelled) {
        // Only a Draining scope is cancelled; a live pass the plan still holds as Running ends as a pass that stopped.
        const auto view = plan.view(unit);
        CHECK(view && (scope.frozen ? is<ReclaimSpent>(view->mode) : is<ReclaimIdle>(view->mode)));
        return;
      }
      checkAfterPass(unit, scope);
    }

    void complete(const std::string& unit) {
      Scope& scope = scopes[unit];
      const bool stalePass = scope.job == Job::Stale && scope.staleRan;
      if (scope.job == Job::Sampling || (scope.job == Job::Stale && !stalePass)) {
        completeSample(unit);
      } else if (scope.job == Job::Running || stalePass) {
        completePass(unit);
      }
    }

    void forget(const std::string& unit) {
      Scope& scope = scopes[unit];
      const bool live = scope.job == Job::Sampling || scope.job == Job::Running;
      CHECK_EQ(plan.forget(unit), live);
      const bool out = live || scope.job == Job::Stale;
      const bool ranOut = scope.job == Job::Running || (scope.job == Job::Stale && scope.staleRan);
      const std::uint64_t counter = scope.refaultCounter;
      scope = Scope{};
      scope.job = out ? Job::Stale : Job::None;
      scope.staleRan = ranOut;
      scope.refaultCounter = counter;
      if (!out) {
        CHECK(!plan.view(unit));
      }
    }

    void checkInvariants() {
      std::optional<std::uint64_t> earliest;
      for (const std::string& unit : kUnits) {
        const Scope& scope = scopes[unit];
        const auto view = plan.view(unit);
        if (!view) {
          CHECK(scope.job == Job::None);
          continue;
        }
        const ReclaimMode& mode = view->mode;
        CHECK(view->level <= kReclaimMaxLevel);
        CHECK_EQ(view->level, scope.level);
        const bool active = is<ReclaimWaiting>(mode) || is<ReclaimSampling>(mode) || is<ReclaimRunning>(mode);
        // Never a pass, a sample or a due time for a scope that is not hidden for good or frozen.
        if (!scope.eligible) {
          CHECK(!active && !is<ReclaimGone>(mode));
        }
        // A tier a hold raised is not the policy's: below the long-hidden tier only a frozen scope qualifies, however
        // low its tier (a memory.relief freeze on mains has the visible one).
        if (scope.tier < Tier::HiddenLong && !scope.frozen) {
          CHECK(!active);
        }
        // An app with a shown window is never reclaimed.
        if (!scope.hidden) {
          CHECK(!active);
        }
        // Nothing while the user reaches for the app.
        if (scope.thawIntent) {
          CHECK(!active);
        }
        // One pass per unbroken frozen period: after it the scope waits for the thaw.
        if (scope.frozen && scope.passedThisFreeze) {
          CHECK(!is<ReclaimWaiting>(mode));
        }
        if (is<ReclaimSpent>(mode)) {
          CHECK(scope.frozen);
          CHECK(scope.job == Job::None);
        }
        // At most one job out per scope, and the plan knows which.
        CHECK_EQ(is<ReclaimSampling>(mode), scope.job == Job::Sampling);
        CHECK_EQ(is<ReclaimRunning>(mode), scope.job == Job::Running);
        CHECK_EQ(is<ReclaimDraining>(mode) || is<ReclaimForgotten>(mode), scope.job == Job::Stale);
        if (const auto* waiting = std::get_if<ReclaimWaiting>(&mode)) {
          CHECK(scope.job == Job::None);
          earliest = std::min(earliest.value_or(waiting->dueMs), waiting->dueMs);
        }
      }
      CHECK(plan.nextDueMs() == earliest);
    }
  };

} // namespace

ANDROMEDA_TEST(aFirstPassStartsAtOnceAndRepeatsAfterTheInterval) {
  ReclaimPlan plan;
  CHECK(!plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, 1000));
  CHECK_EQ(plan.nextDueMs().value_or(0), 1000U);
  CHECK_EQ(plan.take(1000).size(), 1U);
  CHECK(plan.take(1000).empty());
  CHECK_EQ(plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = 0}, 1100).value_or(0), 100 * kMiB);
  plan.finished("u", {.end = ReclaimEnd::Done, .reclaimedBytes = 100 * kMiB}, 2000);
  CHECK_EQ(plan.nextDueMs().value_or(0), 2000 + kReclaimBaseIntervalMs);
}

ANDROMEDA_TEST(aShownOrBrieflyHiddenScopeIsNeverReclaimed) {
  ReclaimPlan plan;
  for (const Tier tier : {Tier::Focus, Tier::Visible, Tier::Hidden, Tier::HiddenLong}) {
    for (const bool frozen : {false, true}) {
      CHECK(!plan.observe("u", {.tier = tier, .hidden = false, .frozen = frozen}, false, 0));
      CHECK(!plan.nextDueMs());
      CHECK(plan.take(1'000'000'000).empty());
    }
  }
  for (const Tier tier : {Tier::Focus, Tier::Visible, Tier::Hidden}) {
    CHECK(!plan.observe("u", {.tier = tier, .hidden = true}, false, 0));
    CHECK(!plan.nextDueMs());
    CHECK(plan.take(1'000'000'000).empty());
  }
}

ANDROMEDA_TEST(aHiddenScopeIsReclaimedOnceForEveryKindOfFreezeWhateverItsTier) {
  for (const Tier tier : {Tier::Focus, Tier::Visible, Tier::Hidden, Tier::HiddenLong}) {
    ReclaimPlan plan;
    CHECK(!plan.observe("u", {.tier = tier, .hidden = true, .frozen = true}, false, 0));
    CHECK_EQ(plan.take(0).size(), 1U);
  }
}

ANDROMEDA_TEST(aScopeTheUserReachesForIsNeverReclaimedAndItsPassStops) {
  ReclaimPlan plan;
  CHECK(!plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true, .thawIntent = true}, false, 0));
  CHECK(!plan.nextDueMs());
  CHECK(!plan.observe("u", {.tier = Tier::Hidden, .hidden = true, .frozen = true, .thawIntent = true}, false, 0));
  CHECK(plan.take(1'000'000'000).empty());
  CHECK(!plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, 5));
  CHECK_EQ(plan.take(5).size(), 1U);
  CHECK(plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = 0}, 6).has_value());
  CHECK(plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true, .thawIntent = true}, false, 7));
  CHECK(!plan.nextDueMs());
  plan.finished("u", {.end = ReclaimEnd::Cancelled, .reclaimedBytes = 30 * kMiB}, 8);
  CHECK(!plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, 9));
  CHECK_EQ(plan.nextDueMs().value_or(0), 8 + kReclaimBaseIntervalMs);
}

ANDROMEDA_TEST(aSwitcherOpenedAndClosedAgainDuringAPassStartsNoNewPassBeforeTheCooldownEnds) {
  ReclaimPlan plan;
  const ReclaimInputs hidden{.tier = Tier::HiddenLong, .hidden = true};
  const ReclaimInputs reaching{.tier = Tier::HiddenLong, .hidden = true, .thawIntent = true};
  (void)plan.observe("u", hidden, false, 0);
  for (int round = 0; round < 3; ++round) {
    const std::uint64_t at = plan.nextDueMs().value_or(0);
    CHECK_EQ(plan.take(at).size(), 1U);
    CHECK(plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = 0}, at).has_value());
    CHECK(plan.observe("u", reaching, false, at + 1));
    plan.finished("u", {.end = ReclaimEnd::Cancelled, .reclaimedBytes = 10 * kMiB}, at + 2);
    CHECK(!plan.observe("u", hidden, false, at + 3));
    CHECK_EQ(plan.nextDueMs().value_or(0), at + 2 + kReclaimBaseIntervalMs);
    CHECK(plan.take(at + 1000).empty());
  }
}

ANDROMEDA_TEST(aSampleThatNoPassFollowedLeavesTheCooldownAlone) {
  ReclaimPlan plan;
  const ReclaimInputs hidden{.tier = Tier::HiddenLong, .hidden = true};
  (void)plan.observe("u", hidden, false, 0);
  (void)plan.take(0);
  CHECK(plan.observe("u", {.tier = Tier::Visible}, false, 1));
  CHECK(!plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = 0}, 2));
  CHECK(!plan.observe("u", hidden, false, 3));
  CHECK_EQ(plan.nextDueMs().value_or(0), 3U);
}

ANDROMEDA_TEST(aPassThatTookNothingLeavesTheLevelAndTheIntervalAlone) {
  ReclaimPlan plan;
  const ReclaimInputs hidden{.tier = Tier::HiddenLong, .hidden = true};
  (void)plan.observe("u", hidden, false, 0);
  std::uint64_t now = 0;
  const auto pass = [&](std::uint64_t counter, std::uint64_t taken) {
    (void)plan.take(now);
    const auto bytes = plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = counter}, now);
    plan.finished("u", {.end = taken > 0 ? ReclaimEnd::Done : ReclaimEnd::NothingCold, .reclaimedBytes = taken}, now);
    now += kReclaimBaseIntervalMs;
    return bytes.value_or(0);
  };
  CHECK_EQ(pass(0, 100 * kMiB), 100 * kMiB);
  CHECK_EQ(pass(50 * kMiB, 0), 50 * kMiB); // refaults: level 1
  CHECK_EQ(plan.view("u")->level, 1U);
  now = plan.nextDueMs().value_or(0);
  CHECK_EQ(pass(500 * kMiB, 0), 50 * kMiB); // the last pass took nothing: no weighing
  CHECK_EQ(plan.view("u")->level, 1U);
}

ANDROMEDA_TEST(aFrozenScopeGetsOnePassPerFreezeAndTheNextOneCountsTheRefaultsOfItsThawedTime) {
  ReclaimPlan plan;
  const ReclaimInputs frozen{.tier = Tier::Hidden, .hidden = true, .frozen = true};
  const ReclaimInputs thawed{.tier = Tier::HiddenLong, .hidden = true};
  CHECK(!plan.observe("u", frozen, false, 0));
  CHECK_EQ(plan.take(0).size(), 1U);
  CHECK_EQ(plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = 0}, 0).value_or(0), 100 * kMiB);
  plan.finished("u", {.end = ReclaimEnd::Done, .reclaimedBytes = 100 * kMiB}, 10);
  CHECK(!plan.nextDueMs());
  CHECK(is<ReclaimSpent>(plan.view("u")->mode));
  CHECK(!plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true, .frozen = true}, false, 20 * kReclaimBaseIntervalMs));
  CHECK(plan.take(20 * kReclaimBaseIntervalMs).empty());
  CHECK(!plan.observe("u", thawed, false, 30 * kReclaimBaseIntervalMs));
  CHECK_EQ(plan.nextDueMs().value_or(0), 30 * kReclaimBaseIntervalMs);
  CHECK_EQ(plan.take(30 * kReclaimBaseIntervalMs).size(), 1U);
  CHECK_EQ(plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = 50 * kMiB}, 30 * kReclaimBaseIntervalMs).value_or(0), 50 * kMiB);
  CHECK_EQ(plan.view("u")->level, 1U);
}

ANDROMEDA_TEST(aThawedScopeWaitsOutTheIntervalOfItsLastPassBeforeTheNextOne) {
  ReclaimPlan plan;
  CHECK(!plan.observe("u", {.tier = Tier::Hidden, .hidden = true, .frozen = true}, false, 0));
  (void)plan.take(0);
  (void)plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = 0}, 0);
  plan.finished("u", {.end = ReclaimEnd::NothingCold, .reclaimedBytes = 0}, 100);
  CHECK(!plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, 200));
  CHECK_EQ(plan.nextDueMs().value_or(0), 100 + kReclaimBaseIntervalMs);
}

ANDROMEDA_TEST(aFrozenPassThatTheTierCutShortDoesNotGetASecondOneInTheSameFreeze) {
  ReclaimPlan plan;
  (void)plan.observe("u", {.tier = Tier::Hidden, .hidden = true, .frozen = true}, false, 0);
  (void)plan.take(0);
  (void)plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = 0}, 1);
  CHECK(plan.observe("u", {.tier = Tier::Visible, .hidden = false, .frozen = true}, false, 2));
  plan.finished("u", {.end = ReclaimEnd::Cancelled, .reclaimedBytes = 20 * kMiB}, 3);
  CHECK(!plan.observe("u", {.tier = Tier::Hidden, .hidden = true, .frozen = true}, false, 4));
  CHECK(!plan.nextDueMs());
  CHECK(plan.take(1'000'000'000).empty());
  CHECK(!plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, 5));
  CHECK_EQ(plan.nextDueMs().value_or(0), 3 + kReclaimBaseIntervalMs);
}

ANDROMEDA_TEST(aRefaultingScopeBacksOffAndAQuietOneReturnsToTheBase) {
  ReclaimPlan plan;
  plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, 0);
  std::uint64_t counter = 0;
  std::uint64_t now = 0;
  const auto pass = [&](std::uint64_t refaultedSince) {
    counter += refaultedSince;
    (void)plan.take(now);
    const auto bytes = plan.sampled("u", {.currentBytes = 800 * kMiB, .refaultBytes = counter}, now);
    plan.finished("u", {.end = ReclaimEnd::Done, .reclaimedBytes = 100 * kMiB}, now);
    return bytes.value_or(0);
  };
  CHECK_EQ(pass(0), 200 * kMiB);
  now += kReclaimBaseIntervalMs;
  CHECK_EQ(pass(11 * kMiB), 100 * kMiB);
  CHECK_EQ(plan.nextDueMs().value_or(0), now + 2 * kReclaimBaseIntervalMs);
  now += 2 * kReclaimBaseIntervalMs;
  CHECK_EQ(pass(5 * kMiB), 100 * kMiB); // between 2 % and 10 %: unchanged
  now += 2 * kReclaimBaseIntervalMs;
  for (int i = 0; i < 8; ++i) {
    pass(50 * kMiB);
    now += kReclaimMaxIntervalMs;
  }
  CHECK_EQ(plan.view("u")->level, kReclaimMaxLevel);
  CHECK(plan.nextDueMs().value_or(0) - (now - kReclaimMaxIntervalMs) <= kReclaimMaxIntervalMs);
  pass(2 * kMiB);
  CHECK_EQ(plan.view("u")->level, 0U);
  CHECK_EQ(plan.nextDueMs().value_or(0), now + kReclaimBaseIntervalMs);
}

ANDROMEDA_TEST(aSmallScopeIsSkippedAndAMinimumPassIsAskedForAHeavyBackoff) {
  ReclaimPlan plan;
  plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, 0);
  (void)plan.take(0);
  CHECK(!plan.sampled("u", {.currentBytes = 63 * kMiB, .refaultBytes = 0}, 10));
  CHECK_EQ(plan.nextDueMs().value_or(0), 10 + kReclaimBaseIntervalMs);
  (void)plan.take(10 + kReclaimBaseIntervalMs);
  CHECK_EQ(plan.sampled("u", {.currentBytes = 64 * kMiB, .refaultBytes = 0}, 10 + kReclaimBaseIntervalMs).value_or(0), 16 * kMiB);
}

ANDROMEDA_TEST(aBatteryDoublesTheBaseInterval) {
  ReclaimPlan plan;
  plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, true, 0);
  (void)plan.take(0);
  (void)plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = 0}, 0);
  plan.finished("u", {.end = ReclaimEnd::NothingCold, .reclaimedBytes = 0}, 0);
  CHECK_EQ(plan.nextDueMs().value_or(0), 2 * kReclaimBaseIntervalMs);
}

ANDROMEDA_TEST(aScopeThatLeavesDuringAJobDropsItsResultAndAReturnWaitsForTheJob) {
  ReclaimPlan plan;
  plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, 0);
  (void)plan.take(0);
  CHECK(plan.observe("u", {.tier = Tier::Focus}, false, 1));
  CHECK(!plan.nextDueMs());
  CHECK(!plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, 2));
  CHECK(plan.take(2).empty());
  CHECK(!plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = 0}, 3));
  CHECK(!plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, 3));
  CHECK_EQ(plan.take(3).size(), 1U);
}

ANDROMEDA_TEST(aMissingCgroupStopsTriesUntilTheScopeLeavesAndComesBack) {
  ReclaimPlan plan;
  plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, 0);
  (void)plan.take(0);
  (void)plan.sampled("u", {.currentBytes = 400 * kMiB, .refaultBytes = 0}, 0);
  plan.finished("u", {.end = ReclaimEnd::Missing, .reclaimedBytes = 0}, 5);
  CHECK(!plan.nextDueMs());
  plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, kReclaimMaxIntervalMs);
  CHECK(plan.take(kReclaimMaxIntervalMs).empty());
  plan.observe("u", {.tier = Tier::Visible}, false, kReclaimMaxIntervalMs);
  plan.observe("u", {.tier = Tier::HiddenLong, .hidden = true}, false, kReclaimMaxIntervalMs);
  CHECK_EQ(plan.take(kReclaimMaxIntervalMs).size(), 1U);
}

// Tier changes, freezes, due passes, samples, pass results (bytes, EAGAIN, ENOENT, errors), forgets and time in any
// order, with stale jobs completing late. The base interval is short in half the runs so every backoff step happens.
ANDROMEDA_TEST(randomSequencesKeepTheReclaimPlanInItsInvariants) {
  for (unsigned seed = 1; seed <= 400; ++seed) {
    std::mt19937 rng(seed);
    Sim sim(seed % 2 == 0 ? 1000 : kReclaimBaseIntervalMs, rng);
    for (int step = 0; step < 600; ++step) {
      sim.now += sim.pick(3) == 0 ? sim.pick(2 * sim.baseMs) : 0;
      if (sim.pick(20) == 0) {
        sim.battery = !sim.battery;
      }
      switch (sim.pick(7)) {
      case 0:
      case 1:
        sim.observe(kUnits[sim.pick(kUnits.size())]);
        break;
      case 2:
        sim.take();
        break;
      case 3:
      case 4:
      case 5:
        sim.complete(kUnits[sim.pick(kUnits.size())]);
        break;
      default:
        if (sim.pick(4) == 0) {
          sim.forget(kUnits[sim.pick(kUnits.size())]);
        }
        break;
      }
      sim.checkInvariants();
    }
  }
}

int main() { return RUN_TESTS(); }
