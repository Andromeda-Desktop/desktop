#include "shell/island/island_queue.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <tuple>
#include <vector>

namespace {

  struct Banner {
    std::uint32_t id = 0;
    std::int32_t timeoutMs = 5000;
    bool critical = false;
  };
  struct Osd {
    int value = 0;
  };
  using Queue = IslandQueue<Banner, Osd>;
  using Mode = Queue::Mode;
  using TimerCmd = Queue::TimerCmd;

  struct FakeTimer {
    bool running = false;
    void apply(TimerCmd cmd) {
      if (cmd == TimerCmd::Start) {
        running = true;
      } else if (cmd == TimerCmd::Stop) {
        running = false;
      }
    }
  };

  Banner randomBanner(std::mt19937& rng, std::uint32_t id) {
    return Banner{.id = id, .timeoutMs = (rng() % 4) == 0 ? 0 : 5000, .critical = (rng() % 5) == 0};
  }

  void testRandomSequencesKeepInvariants() {
    std::mt19937 rng(0x15a1);
    for (int run = 0; run < 2000; ++run) {
      Queue queue;
      // Every other run: banners have a place of their own, so an OSD covers none.
      const bool apart = (run & 1) != 0;
      (void)queue.setApart(apart);
      FakeTimer bannerTimer;
      FakeTimer osdTimer;
      std::uint32_t nextId = 1;
      bool active = false;
      bool timedCall = false;
      bool hovered = false;
      bool restless = false;
      // Banners pushed and not yet reported as ended or released.
      std::set<std::uint32_t> held;
      std::set<std::uint32_t> everHeld;
      // Arrival order: a push, or an update that changes the urgency, makes the banner the newest of its class.
      std::map<std::uint32_t, std::uint64_t> arrival;
      std::uint64_t nextArrival = 1;
      for (int step = 0; step < 60; ++step) {
        Queue::Step result;
        bool pushed = false;
        bool ended = false;
        const bool criticalFront = queue.banner().has_value() && queue.banner()->critical;
        const std::optional<std::uint32_t> front =
            queue.banner().has_value() ? std::optional(queue.banner()->id) : std::nullopt;
        std::set<std::uint32_t> normalsBefore;
        for (const Banner& waiting : queue.queued()) {
          if (!waiting.critical) {
            normalsBefore.insert(waiting.id);
          }
        }
        const auto before = std::tuple(
            queue.osd().has_value(), queue.banner().has_value() ? queue.banner()->id : 0U, queue.mode()
        );
        switch (std::uniform_int_distribution<int>(0, 10)(rng)) {
        case 0:
          result = queue.showOsd(Osd{.value = step});
          break;
        case 1:
          if (!osdTimer.running) {
            continue;
          }
          osdTimer.running = false;
          result = queue.endOsd();
          break;
        case 2:
          result = queue.endOsd();
          break;
        case 3:
          active = (rng() & 1U) != 0;
          timedCall = (rng() & 1U) != 0;
          hovered = (rng() & 1U) != 0;
          restless = (rng() & 1U) != 0;
          result = queue.setActivity(activityHidesBanner(active, timedCall, hovered, restless));
          break;
        case 4: {
          Banner banner = randomBanner(rng, nextId++);
          held.insert(banner.id);
          arrival[banner.id] = nextArrival++;
          result = queue.push(banner);
          pushed = true;
          break;
        }
        case 5:
          if (!bannerTimer.running) {
            continue;
          }
          bannerTimer.running = false;
          result = queue.endBanner();
          ended = true;
          break;
        case 6:
          result = queue.endBanner();
          ended = true;
          break;
        case 7: {
          const std::uint32_t id = nextId > 1 ? 1 + (rng() % (nextId - 1)) : 0;
          result = queue.dropIf([id](const Banner& b) { return b.id == id; });
          break;
        }
        case 8:
          result = queue.hold();
          break;
        case 9:
          result = queue.release();
          break;
        default: {
          const std::uint32_t id = nextId > 1 ? 1 + (rng() % (nextId - 1)) : 0;
          const Banner banner = randomBanner(rng, id);
          std::optional<bool> wasCritical;
          if (queue.banner().has_value() && queue.banner()->id == id) {
            wasCritical = queue.banner()->critical;
          }
          for (const Banner& waiting : queue.queued()) {
            if (waiting.id == id) {
              wasCritical = waiting.critical;
            }
          }
          TEST_CHECK(queue.update(banner, result) == wasCritical.has_value());
          if (wasCritical.has_value() && *wasCritical != banner.critical) {
            arrival[id] = nextArrival++;
          }
          break;
        }
        }
        bannerTimer.apply(result.banner);
        osdTimer.apply(result.osd);

        // Every banner that leaves the island is reported once, so its notification never stays open unseen.
        std::set<std::uint32_t> released;
        for (const std::uint32_t id : result.released) {
          TEST_CHECK(held.erase(id) == 1);
          released.insert(id);
        }
        if (result.ended.has_value()) {
          TEST_CHECK(held.erase(*result.ended) == 1);
        }
        // Only the banner that showed ends; the rest are released to their notification's own clock.
        TEST_CHECK(result.ended == (ended ? front : std::nullopt));
        std::set<std::uint32_t> inQueue;
        if (queue.banner().has_value()) {
          inQueue.insert(queue.banner()->id);
        }
        for (const Banner& waiting : queue.queued()) {
          inQueue.insert(waiting.id);
        }
        TEST_CHECK(inQueue == held);
        // Ending a banner releases none: the ones behind it show next.
        if (ended) {
          TEST_CHECK(released.empty());
        }
        // Only a push beyond the limit releases, oldest first, and never a critical or a held banner.
        std::vector<std::uint64_t> kept;
        for (const Banner& waiting : queue.queued()) {
          if (!waiting.critical && waiting.id != queue.held()) {
            kept.push_back(arrival[waiting.id]);
          }
        }
        TEST_CHECK(kept.size() <= Queue::kNormalBanners);
        if (pushed) {
          for (const std::uint32_t id : released) {
            TEST_CHECK(normalsBefore.contains(id) || (front == id && !criticalFront));
            TEST_CHECK(std::ranges::all_of(kept, [&](std::uint64_t at) { return at > arrival[id]; }));
            TEST_CHECK(id != queue.held());
          }
        }
        // A normal banner never covers a critical one.
        if (pushed && criticalFront) {
          TEST_CHECK(queue.banner().has_value() && queue.banner()->critical);
        }

        // The banner timer runs exactly while the banner shows and can expire; a compact timed call shows it.
        const bool covered = queue.osd().has_value() && !apart;
        const bool shown = !covered && queue.banner().has_value()
                           && (!active || (timedCall && !hovered && !restless));
        const bool timed = shown && queue.banner()->timeoutMs != 0 && queue.held() != queue.banner()->id;
        TEST_CHECK(bannerTimer.running == timed);
        TEST_CHECK(queue.bannerShows() == shown);
        // A held banner is the current one, or waits at the queue front while an OSD covers it.
        if (const auto held = queue.held(); held.has_value()) {
          if (covered) {
            TEST_CHECK(!queue.queued().empty() && queue.queued().front().id == *held);
          } else {
            TEST_CHECK(queue.banner().has_value() && queue.banner()->id == *held);
          }
        }
        TEST_CHECK(queue.bannerTimerRunning() == timed);
        TEST_CHECK(osdTimer.running == queue.osd().has_value());
        // A free island never leaves banners waiting in the queue.
        TEST_CHECK(covered || queue.banner().has_value() || queue.queued().empty());
        TEST_CHECK(!covered || !queue.banner().has_value());
        // Newest first: a push shows the new banner unless an OSD, a critical banner or a held banner keeps the island
        // (behind a held banner the new one waits right behind it); apart from ever-held banners, each class runs from
        // newer to older.
        if (pushed && !covered && !criticalFront && !queue.held().has_value()) {
          TEST_CHECK(queue.banner().has_value() && queue.banner()->id == nextId - 1);
        }
        if (pushed && queue.held().has_value()) {
          TEST_CHECK(!queue.queued().empty());
          const std::size_t behind = covered ? 1 : 0;
          TEST_CHECK(queue.queued().size() > behind && queue.queued()[behind].id == nextId - 1);
        }
        if (const auto heldId = queue.held(); heldId.has_value()) {
          everHeld.insert(*heldId);
        }
        std::uint64_t newerNormal =
            queue.banner().has_value() && !queue.banner()->critical && !everHeld.contains(queue.banner()->id)
                ? arrival[queue.banner()->id]
                : UINT64_MAX;
        std::uint64_t newerCritical = UINT64_MAX;
        for (const Banner& waiting : queue.queued()) {
          if (everHeld.contains(waiting.id)) {
            continue;
          }
          std::uint64_t& newer = waiting.critical ? newerCritical : newerNormal;
          TEST_CHECK(arrival[waiting.id] < newer);
          newer = arrival[waiting.id];
          // A critical banner never waits behind a normal one that was not held.
          TEST_CHECK(!waiting.critical || !queue.banner().has_value() || queue.banner()->critical
                     || everHeld.contains(queue.banner()->id));
        }
        // A step that reports no change leaves the face as it was.
        const auto after = std::tuple(
            queue.osd().has_value(), queue.banner().has_value() ? queue.banner()->id : 0U, queue.mode()
        );
        TEST_CHECK(result.changed || before == after);
      }
    }
  }

  void testBurstShowsEveryBanner() {
    Queue queue;
    for (std::uint32_t id = 1; id <= 3; ++id) {
      TEST_CHECK(queue.push(Banner{.id = id}).released.empty());
    }
    TEST_CHECK(queue.banner()->id == 3 && queue.waiting() == 2);
    // The older ones come back one by one, each with its own time.
    for (const std::uint32_t id : {3U, 2U, 1U}) {
      TEST_CHECK(queue.banner()->id == id && queue.bannerTimerRunning());
      const auto step = queue.endBanner();
      TEST_CHECK(step.ended == id && step.released.empty());
      TEST_CHECK(step.banner == (id > 1 ? TimerCmd::Start : TimerCmd::Stop));
    }
    TEST_CHECK(queue.mode() == Mode::Rest && queue.waiting() == 0);
  }

  void testLongBurstKeepsTheThreeNewest() {
    Queue queue;
    for (std::uint32_t id = 1; id <= 3; ++id) {
      (void)queue.push(Banner{.id = id});
    }
    TEST_CHECK((queue.push(Banner{.id = 4}).released == std::vector<std::uint32_t>{1}));
    // A critical banner takes no place of a normal one and is not released for one.
    TEST_CHECK(queue.push(Banner{.id = 5, .critical = true}).released.empty());
    TEST_CHECK(queue.banner()->id == 5 && queue.waiting() == 3);
    TEST_CHECK((queue.push(Banner{.id = 6}).released == std::vector<std::uint32_t>{2}));
    TEST_CHECK(queue.banner()->id == 5 && queue.queued().front().id == 6);
  }

  void testCriticalStaysInFront() {
    Queue queue;
    (void)queue.push(Banner{.id = 1});
    (void)queue.push(Banner{.id = 2, .timeoutMs = 0, .critical = true});
    (void)queue.push(Banner{.id = 3});
    TEST_CHECK(queue.banner()->id == 2);
    (void)queue.push(Banner{.id = 4, .critical = true});
    TEST_CHECK(queue.banner()->id == 4);
    // The newer critical ends: the older critical one shows again, without a timer, and the normal ones still wait.
    auto step = queue.endBanner();
    TEST_CHECK(step.ended == 4U && step.released.empty());
    TEST_CHECK(queue.banner()->id == 2 && queue.queued().size() == 2);
    TEST_CHECK(!queue.bannerTimerRunning());
    // The last critical ends: the newest normal one, which came during it, shows; the older one waits behind it.
    step = queue.endBanner();
    TEST_CHECK(step.ended == 2U && step.released.empty());
    TEST_CHECK(queue.banner()->id == 3 && queue.bannerTimerRunning());
    step = queue.endBanner();
    TEST_CHECK(step.ended == 3U && queue.banner()->id == 1);
    TEST_CHECK(queue.endBanner().ended == 1U && queue.mode() == Mode::Rest);
  }

  void testUrgencyChangeReordersTheBanner() {
    Queue queue;
    (void)queue.push(Banner{.id = 1});
    (void)queue.push(Banner{.id = 2});
    Queue::Step step;
    TEST_CHECK(queue.update(Banner{.id = 1, .timeoutMs = 0, .critical = true}, step));
    TEST_CHECK(step.changed && queue.banner()->id == 1 && queue.banner()->critical);
    TEST_CHECK(queue.update(Banner{.id = 1}, step));
    TEST_CHECK(queue.banner()->id == 1 && !queue.banner()->critical);
    TEST_CHECK(queue.endBanner().released.empty() && queue.banner()->id == 2);
  }

  void testReplaceRestartsTheShownTimeout() {
    Queue queue;
    (void)queue.push(Banner{.id = 1});
    Queue::Step step;
    TEST_CHECK(queue.update(Banner{.id = 1}, step) && step.banner == TimerCmd::Start);
    (void)queue.push(Banner{.id = 2});
    step = {};
    TEST_CHECK(queue.update(Banner{.id = 1}, step) && step.banner == TimerCmd::Keep);
  }

  void testOsdLeavesABannerInItsOwnPlace() {
    Queue queue;
    (void)queue.setApart(true);
    (void)queue.push(Banner{.id = 1});
    auto step = queue.showOsd(Osd{.value = 1});
    TEST_CHECK(step.changed && step.banner == TimerCmd::Keep && queue.bannerShows() && queue.bannerTimerRunning());
    TEST_CHECK(queue.push(Banner{.id = 2}).changed && queue.banner()->id == 2);
    TEST_CHECK(queue.endOsd().banner == TimerCmd::Keep && queue.banner()->id == 2);
    // A layout where both share the island comes while a level shows: the banner waits, and has its whole time after.
    (void)queue.showOsd(Osd{.value = 2});
    step = queue.setApart(false);
    TEST_CHECK(step.changed && step.banner == TimerCmd::Stop && !queue.banner().has_value() && queue.queued().front().id == 2);
    step = queue.setApart(true);
    TEST_CHECK(step.changed && step.banner == TimerCmd::Start && queue.bannerShows() && queue.banner()->id == 2);
  }

  void testBannerWaitsBehindActivity() {
    Queue queue;
    (void)queue.setActivity(true);
    const auto pushed = queue.push(Banner{.id = 1});
    TEST_CHECK(pushed.banner != TimerCmd::Start);
    TEST_CHECK(queue.mode() == Mode::Activity && queue.banner().has_value());
    TEST_CHECK(queue.setActivity(false).banner == TimerCmd::Start);
  }

  // A card opens over the shown banner and closes again: the banner comes back with its whole time, and a critical one
  // that arrived meanwhile stood in front and could end.
  void testBannerWaitsUnderAnOpenCard() {
    Queue queue;
    TEST_CHECK(!queue.bannerHidden());
    (void)queue.push(Banner{.id = 1});
    TEST_CHECK(queue.setActivity(true).banner == TimerCmd::Stop && queue.bannerHidden());
    (void)queue.push(Banner{.id = 2, .critical = true});
    TEST_CHECK(queue.banner()->id == 2);
    TEST_CHECK(queue.setActivity(false).banner == TimerCmd::Start); // the island shows it over the card
    const auto ended = queue.endBanner();
    TEST_CHECK(ended.ended == 2 && queue.banner()->id == 1);
    TEST_CHECK(queue.setActivity(true).banner == TimerCmd::Stop);
    TEST_CHECK(queue.setActivity(false).banner == TimerCmd::Start && queue.banner()->id == 1);
  }

  void testCompactTimedCallShowsAndExpiresTheBanner() {
    Queue queue;
    (void)queue.setActivity(activityHidesBanner(true, true, false, false));
    TEST_CHECK(queue.push(Banner{.id = 1}).banner == TimerCmd::Start);
    TEST_CHECK(queue.setActivity(activityHidesBanner(true, true, true, false)).banner == TimerCmd::Stop);
  }

  void testDroppedOsdDrainsTheQueue() {
    Queue queue;
    (void)queue.showOsd(Osd{});
    (void)queue.push(Banner{.id = 1});
    const auto ended = queue.endOsd();
    TEST_CHECK(ended.osd == TimerCmd::Stop && ended.banner == TimerCmd::Start);
    TEST_CHECK(queue.mode() == Mode::Banner && queue.banner()->id == 1);
  }

  void testHeldBannerKeepsTheIsland() {
    Queue queue;
    (void)queue.push(Banner{.id = 1});
    TEST_CHECK(queue.hold().banner == TimerCmd::Stop);
    const auto pushed = queue.push(Banner{.id = 2});
    TEST_CHECK(pushed.changed && pushed.banner == TimerCmd::Keep);
    TEST_CHECK(queue.banner()->id == 1 && queue.queued().front().id == 2);
    (void)queue.showOsd(Osd{});
    (void)queue.push(Banner{.id = 3});
    (void)queue.endOsd();
    TEST_CHECK(queue.banner()->id == 1 && queue.queued()[0].id == 3 && queue.queued()[1].id == 2);
    const auto ended = queue.endBanner();
    TEST_CHECK(!queue.held().has_value() && queue.banner()->id == 3 && ended.banner == TimerCmd::Start);
  }

  void testRecordingRestsCompactOnlyInALane() {
    // timed, call, lane, status: a recording keeps its card in a bar row, so nothing ticks there.
    TEST_CHECK(!activityRestsCompact(true, false, false, false));
    TEST_CHECK(activityRestsCompact(true, false, true, false));
    TEST_CHECK(activityRestsCompact(true, true, false, false));
    TEST_CHECK(!activityRestsCompact(false, true, true, false));
  }

  void testStatusRestsCompactInEveryBar() {
    // A paused job never takes the island over as a card, in a row or a lane.
    TEST_CHECK(activityRestsCompact(false, false, false, true));
    TEST_CHECK(activityRestsCompact(false, false, true, true));
  }

} // namespace

TEST_MAIN(island_queue) {
  testRandomSequencesKeepInvariants();
  testBurstShowsEveryBanner();
  testLongBurstKeepsTheThreeNewest();
  testCriticalStaysInFront();
  testUrgencyChangeReordersTheBanner();
  testReplaceRestartsTheShownTimeout();
  testOsdLeavesABannerInItsOwnPlace();
  testBannerWaitsBehindActivity();
  testBannerWaitsUnderAnOpenCard();
  testCompactTimedCallShowsAndExpiresTheBanner();
  testDroppedOsdDrainsTheQueue();
  testHeldBannerKeepsTheIsland();
  testRecordingRestsCompactOnlyInALane();
  testStatusRestsCompactInEveryBar();
  return 0;
}
