#include "shell/island/island_queue.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace {

  struct Banner {
    std::uint32_t id = 0;
    std::int32_t timeoutMs = 5000;
    BannerRank rank = BannerRank::Normal;
    std::string thread;
    std::uint32_t card = id;
    std::uint32_t count = 1;
    int text = 0;
    [[nodiscard]] bool adds(const Banner& shown) const { return !thread.empty() && thread == shown.thread && text != shown.text; }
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
    static constexpr const char* kThreads[] = {"", "", "ana", "ben"};
    static constexpr BannerRank kRanks[] = {BannerRank::Normal, BannerRank::Normal, BannerRank::Normal, BannerRank::Normal,
                                            BannerRank::Normal, BannerRank::Call, BannerRank::Urgent};
    return Banner{
        .id = id, .timeoutMs = (rng() % 4) == 0 ? 0 : 5000, .rank = kRanks[rng() % 7], .thread = kThreads[rng() % 4]
    };
  }

  // The current banner, then the waiting ones.
  std::vector<Banner> all(const Queue& queue) {
    std::vector<Banner> out;
    if (queue.banner().has_value()) {
      out.push_back(*queue.banner());
    }
    out.insert(out.end(), queue.queued().begin(), queue.queued().end());
    return out;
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
      // Arrival order: a push, or an update that changes the urgency, makes the banner the last of its class. The next
      // message of a chat keeps the chat's place.
      std::map<std::uint32_t, std::uint64_t> arrival;
      std::uint64_t nextArrival = 1;
      // Banners whose urgency changed while the user replied to them: they stay in front, whoever came before them.
      std::set<std::uint32_t> stayed;
      std::optional<std::uint32_t> draft; // the banner with an open reply field
      for (int step = 0; step < 60; ++step) {
        Queue::Step result;
        bool pushed = false;
        bool ended = false;
        std::optional<Banner> joined; // the banner of the same chat that a push replaces
        std::optional<std::uint32_t> updated;
        const std::optional<Banner> frontBefore = queue.banner();
        const bool showedBefore = queue.bannerShows();
        const auto heldBefore = queue.held();
        const std::optional<std::uint32_t> front =
            frontBefore.has_value() ? std::optional(frontBefore->id) : std::nullopt;
        const auto before = std::tuple(
            queue.osd().has_value(), queue.banner().has_value() ? queue.banner()->id : 0U, queue.mode()
        );
        switch (std::uniform_int_distribution<int>(0, 11)(rng)) {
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
          for (const Banner& b : all(queue)) {
            if (!joined.has_value() && !b.thread.empty() && b.thread == banner.thread && b.rank == banner.rank
                && b.id != queue.held() && b.id != draft) {
              joined = b;
            }
          }
          held.insert(banner.id);
          arrival[banner.id] = joined.has_value() ? arrival[joined->id] : nextArrival++;
          if (joined.has_value() && stayed.contains(joined->id)) {
            stayed.insert(banner.id);
          }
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
        case 10:
          draft = (rng() & 1U) != 0 ? front : std::nullopt;
          queue.setDraft(draft);
          break;
        default: {
          const std::uint32_t id = nextId > 1 ? 1 + (rng() % (nextId - 1)) : 0;
          const Banner banner = randomBanner(rng, id);
          std::optional<BannerRank> wasRank;
          if (queue.banner().has_value() && queue.banner()->id == id) {
            wasRank = queue.banner()->rank;
          }
          for (const Banner& waiting : queue.queued()) {
            if (waiting.id == id) {
              wasRank = waiting.rank;
            }
          }
          // A changed urgency is a push: it may join its chat's banner of that urgency.
          std::optional<Banner> mate;
          for (const Banner& b : all(queue)) {
            if (!mate.has_value() && b.id != id && !b.thread.empty() && b.thread == banner.thread
                && b.rank == banner.rank && b.id != queue.held() && b.id != draft) {
              mate = b;
            }
          }
          TEST_CHECK(queue.update(banner, result) == wasRank.has_value());
          updated = id;
          if (wasRank.has_value() && *wasRank != banner.rank) {
            arrival[id] = mate.has_value() ? arrival[mate->id] : nextArrival++;
            if (heldBefore == id || (mate.has_value() && stayed.contains(mate->id))) {
              stayed.insert(id);
            } else {
              stayed.erase(id);
            }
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
        // A push releases what it replaces, what it covers, and beyond the limit the one that waits longest.
        std::vector<std::uint64_t> kept;
        for (const Banner& waiting : queue.queued()) {
          if (waiting.rank == BannerRank::Normal && waiting.id != queue.held() && waiting.id != draft) {
            kept.push_back(arrival[waiting.id]);
          }
        }
        TEST_CHECK(kept.size() <= Queue::kNormalBanners);
        if (pushed && joined.has_value()) {
          TEST_CHECK(released == std::set<std::uint32_t>{joined->id});
          const auto now = all(queue);
          const auto it = std::ranges::find(now, nextId - 1, &Banner::id);
          TEST_CHECK(it != now.end() && it->card == joined->card && it->count == joined->count + 1);
        } else if (pushed) {
          for (const std::uint32_t id : released) {
            TEST_CHECK(id != heldBefore && id != draft);
            TEST_CHECK(id == front || std::ranges::all_of(kept, [&](std::uint64_t at) { return at > arrival[id]; }));
          }
        }
        // The shown banner leaves only for its chat's next message, or for a higher rank while nobody holds it.
        if (pushed && showedBefore && queue.banner()->id != *front) {
          TEST_CHECK((joined.has_value() && joined->id == *front)
                     || (queue.banner()->rank > frontBefore->rank && heldBefore != front));
        }
        // A timed banner that another one took the island from never comes back.
        if (showedBefore && queue.bannerShows() && queue.banner()->id != *front && frontBefore->timeoutMs != 0
            && updated != front) {
          TEST_CHECK(inQueue.contains(*front) == ((front == draft || frontBefore->rank != BannerRank::Normal) && !ended
                                                     && !released.contains(*front)));
        }

        // The banner timer runs exactly while the banner shows and can expire; a compact timed call shows it.
        const bool covered = queue.osd().has_value() && !apart;
        const bool shown = !covered && queue.banner().has_value()
                           && (!active || (timedCall && !hovered && !restless));
        const bool timed = shown && queue.banner()->timeoutMs != 0 && queue.held() != queue.banner()->id;
        TEST_CHECK(bannerTimer.running == timed);
        TEST_CHECK(queue.bannerShows() == shown);
        // A held banner is the current one, or waits while an OSD covers it and is the current one again after it.
        if (const auto held = queue.held(); held.has_value()) {
          if (covered) {
            TEST_CHECK(std::ranges::contains(queue.queued(), *held, &Banner::id));
          } else {
            TEST_CHECK(queue.banner().has_value() && queue.banner()->id == *held);
          }
        }
        TEST_CHECK(queue.bannerTimerRunning() == timed);
        TEST_CHECK(osdTimer.running == queue.osd().has_value());
        // A free island never leaves banners waiting in the queue.
        TEST_CHECK(covered || queue.banner().has_value() || queue.queued().empty());
        TEST_CHECK(!covered || !queue.banner().has_value());
        // First in, first out within each rank; a higher one waits behind a lower one only while that is held.
        std::map<BannerRank, std::uint64_t> lastOf;
        for (const Banner& b : all(queue)) {
          if (b.id == queue.held() || stayed.contains(b.id)) {
            continue;
          }
          std::uint64_t& last = lastOf[b.rank];
          TEST_CHECK(arrival[b.id] > last);
          last = arrival[b.id];
        }
        TEST_CHECK(!queue.banner().has_value() || queue.held() == queue.banner()->id
                   || std::ranges::none_of(queue.queued(), [&](const Banner& b) { return b.rank > queue.banner()->rank; }));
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
    TEST_CHECK(queue.banner()->id == 1 && queue.waiting() == 2);
    // One after the other, each once and with its own time.
    for (const std::uint32_t id : {1U, 2U, 3U}) {
      TEST_CHECK(queue.banner()->id == id && queue.bannerTimerRunning());
      const auto step = queue.endBanner();
      TEST_CHECK(step.ended == id && step.released.empty());
      TEST_CHECK(step.banner == (id < 3 ? TimerCmd::Start : TimerCmd::Stop));
    }
    TEST_CHECK(queue.mode() == Mode::Rest && queue.waiting() == 0);
  }

  void testLongBurstKeepsTheShownAndTheTwoNewest() {
    Queue queue;
    for (std::uint32_t id = 1; id <= 3; ++id) {
      (void)queue.push(Banner{.id = id});
    }
    TEST_CHECK((queue.push(Banner{.id = 4}).released == std::vector<std::uint32_t>{2}));
    TEST_CHECK(queue.banner()->id == 1);
    // A critical banner takes the island at once; the one it covers does not come back.
    TEST_CHECK((queue.push(Banner{.id = 5, .rank = BannerRank::Urgent}).released == std::vector<std::uint32_t>{1}));
    TEST_CHECK(queue.banner()->id == 5 && queue.waiting() == 2);
    TEST_CHECK(queue.endBanner().released.empty() && queue.banner()->id == 3);
  }

  void testAChatKeepsOneCard() {
    Queue queue;
    (void)queue.push(Banner{.id = 1, .thread = "ana"});
    (void)queue.push(Banner{.id = 2, .thread = "ben"});
    auto step = queue.push(Banner{.id = 3, .thread = "ana"});
    TEST_CHECK(step.changed && step.banner == TimerCmd::Start && step.released == std::vector<std::uint32_t>{1});
    TEST_CHECK(queue.banner()->id == 3 && queue.banner()->card == 1 && queue.banner()->count == 2);
    // The phone may send the next message as an update of the same notification; the same text again adds none.
    TEST_CHECK(queue.update(Banner{.id = 3, .thread = "ana", .text = 1}, step) && queue.banner()->count == 3);
    TEST_CHECK(queue.update(Banner{.id = 3, .thread = "ana", .text = 1}, step) && queue.banner()->count == 3);
    step = queue.push(Banner{.id = 4, .thread = "ben"});
    TEST_CHECK(!step.changed && queue.waiting() == 1 && queue.queued().front().id == 4 && queue.queued().front().count == 2);
    // The user replies to Ana: her next message waits for its own card.
    (void)queue.hold();
    TEST_CHECK(queue.push(Banner{.id = 5, .thread = "ana"}).released.empty());
    TEST_CHECK(queue.banner()->id == 3 && queue.waiting() == 2);
  }

  void testCriticalStaysInFront() {
    Queue queue;
    // A normal one without a timer still waits for the user, so it comes back after the critical ones.
    (void)queue.push(Banner{.id = 1, .timeoutMs = 0});
    (void)queue.push(Banner{.id = 2, .timeoutMs = 0, .rank = BannerRank::Urgent});
    (void)queue.push(Banner{.id = 3});
    (void)queue.push(Banner{.id = 4, .rank = BannerRank::Urgent});
    TEST_CHECK(queue.banner()->id == 2 && !queue.bannerTimerRunning());
    auto step = queue.endBanner();
    TEST_CHECK(step.ended == 2U && step.released.empty());
    TEST_CHECK(queue.banner()->id == 4 && queue.bannerTimerRunning());
    TEST_CHECK(queue.endBanner().ended == 4U && queue.banner()->id == 1);
    TEST_CHECK(queue.endBanner().ended == 1U && queue.banner()->id == 3);
    TEST_CHECK(queue.endBanner().ended == 3U && queue.mode() == Mode::Rest);
  }

  void testAnAlarmComesBeforeACall() {
    Queue queue;
    (void)queue.push(Banner{.id = 1});
    TEST_CHECK(queue.push(Banner{.id = 2, .rank = BannerRank::Call}).released == std::vector<std::uint32_t>{1});
    TEST_CHECK(queue.push(Banner{.id = 3, .rank = BannerRank::Urgent}).released.empty() && queue.banner()->id == 3);
    for (const std::uint32_t id : {4U, 5U, 6U, 7U}) {
      (void)queue.push(Banner{.id = id});
    }
    TEST_CHECK(queue.endBanner().released.empty() && queue.banner()->id == 2);
  }

  void testUrgencyChangeReordersTheBanner() {
    Queue queue;
    (void)queue.push(Banner{.id = 1});
    (void)queue.push(Banner{.id = 2});
    Queue::Step step;
    TEST_CHECK(queue.update(Banner{.id = 2, .timeoutMs = 0, .rank = BannerRank::Urgent}, step));
    TEST_CHECK(step.changed && queue.banner()->id == 2 && step.released == std::vector<std::uint32_t>{1});
    (void)queue.push(Banner{.id = 3});
    // No longer critical: it goes behind the normal one that waits.
    TEST_CHECK(queue.update(Banner{.id = 2}, step));
    TEST_CHECK(queue.banner()->id == 3 && queue.queued().front().id == 2);
  }

  void testReplaceRestartsTheShownTimeout() {
    Queue queue;
    (void)queue.push(Banner{.id = 1});
    Queue::Step step;
    TEST_CHECK(queue.update(Banner{.id = 1}, step) && step.banner == TimerCmd::Start);
    (void)queue.push(Banner{.id = 2});
    step = {};
    TEST_CHECK(queue.update(Banner{.id = 2}, step) && step.banner == TimerCmd::Keep);
  }

  void testOsdLeavesABannerInItsOwnPlace() {
    Queue queue;
    (void)queue.setApart(true);
    (void)queue.push(Banner{.id = 1});
    auto step = queue.showOsd(Osd{.value = 1});
    TEST_CHECK(step.changed && step.banner == TimerCmd::Keep && queue.bannerShows() && queue.bannerTimerRunning());
    TEST_CHECK(!queue.push(Banner{.id = 2}).changed && queue.banner()->id == 1);
    TEST_CHECK(queue.endOsd().banner == TimerCmd::Keep && queue.endBanner().ended == 1U && queue.banner()->id == 2);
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
    (void)queue.push(Banner{.id = 2, .rank = BannerRank::Urgent});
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
    TEST_CHECK(!pushed.changed && pushed.banner == TimerCmd::Keep);
    TEST_CHECK(queue.banner()->id == 1 && queue.queued().front().id == 2);
    (void)queue.showOsd(Osd{});
    (void)queue.push(Banner{.id = 3, .rank = BannerRank::Urgent});
    (void)queue.endOsd();
    TEST_CHECK(queue.banner()->id == 1 && queue.queued()[0].id == 2 && queue.queued()[1].id == 3);
    const auto ended = queue.endBanner();
    TEST_CHECK(!queue.held().has_value() && queue.banner()->id == 3 && ended.banner == TimerCmd::Start);
  }

  void testADraftOutlivesWhatComesAfterIt() {
    Queue queue;
    (void)queue.push(Banner{.id = 1, .thread = "ana"});
    queue.setDraft(1);
    TEST_CHECK(queue.bannerTimerRunning());
    TEST_CHECK(queue.push(Banner{.id = 2, .thread = "ana"}).released.empty() && queue.banner()->id == 1);
    TEST_CHECK(queue.push(Banner{.id = 3, .rank = BannerRank::Urgent}).released.empty() && queue.banner()->id == 3);
    for (const std::uint32_t id : {4U, 5U, 6U}) {
      (void)queue.push(Banner{.id = id});
    }
    (void)queue.endBanner();
    TEST_CHECK(queue.banner()->id == 1 && queue.bannerTimerRunning());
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
  testLongBurstKeepsTheShownAndTheTwoNewest();
  testAChatKeepsOneCard();
  testCriticalStaysInFront();
  testAnAlarmComesBeforeACall();
  testUrgencyChangeReordersTheBanner();
  testReplaceRestartsTheShownTimeout();
  testOsdLeavesABannerInItsOwnPlace();
  testBannerWaitsBehindActivity();
  testBannerWaitsUnderAnOpenCard();
  testCompactTimedCallShowsAndExpiresTheBanner();
  testDroppedOsdDrainsTheQueue();
  testHeldBannerKeepsTheIsland();
  testADraftOutlivesWhatComesAfterIt();
  testRecordingRestsCompactOnlyInALane();
  testStatusRestsCompactInEveryBar();
  return 0;
}
