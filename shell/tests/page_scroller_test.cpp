// Table and property tests of the planner of a page that scrolls by itself.
//
// Property: seeded random pages (length, area, rows per notch, pictures that are lost by chance or by a long jump,
// pages that grow late, areas that never rest, Stop and Gone at any time) behind a model of the stitcher. Invariants:
// the run ends; no step goes out before the timer of the one before ran out; nothing follows End; a step down is never
// longer than one that lost the page.
#include "capture/page_scroller.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <print>
#include <random>
#include <string>
#include <variant>
#include <vector>

using namespace page_scroller;
using page_stitcher::Edge;
using page_stitcher::Full;
using page_stitcher::Grew;
using page_stitcher::Lost;
using page_stitcher::Same;
using page_stitcher::Seen;

namespace {

  int g_failures = 0;
  std::string g_where;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      std::println(stderr, "FAIL {}: {}", g_where, what);
    }
  }

  using Actions = std::vector<Action>;

  std::string describe(const Actions& actions) {
    std::string text;
    for (const Action& action : actions) {
      if (const auto* step = std::get_if<Step>(&action)) {
        text += "step " + std::to_string(step->notches) + "; ";
      } else if (const auto* wait = std::get_if<WaitQuiet>(&action)) {
        text += "wait " + std::to_string(wait->time.count()) + "; ";
      } else {
        text += "end " + std::to_string(static_cast<int>(std::get<End>(action).reason)) + "; ";
      }
    }
    return text.empty() ? "nothing" : text;
  }

  void expect(PageScroller& scroller, const Event& event, const Actions& want, const std::string& label) {
    const Actions got = scroller.handle(event);
    check(got == want, label + ": got " + describe(got) + " not " + describe(want));
  }

  Actions step(int notches) { return {Step{notches}, WaitQuiet{notches < 0 ? kSlowSettle : kSettle}}; }
  Actions again(int notches) { return {Step{notches}, WaitQuiet{kSlowSettle}}; }
  Actions rearm() { return {WaitQuiet{kSettle}}; }
  Actions end(Reason reason) { return {End{reason}}; }
  const Actions kNothing;

  // A planner that saw the first picture of a 500 row area and was started.
  PageScroller started() {
    PageScroller scroller;
    expect(scroller, Picture{page_stitcher::Started{}, 500}, kNothing, "the first picture");
    expect(scroller, page_scroller::Started{}, step(1), "start");
    return scroller;
  }

  // The first step moved `rows`; the picture after it and the next step.
  void grow(PageScroller& scroller, int rows, int pageRows, int next) {
    expect(scroller, Picture{Grew{rows, Edge::End}, pageRows}, rearm(), "a picture that grew");
    expect(scroller, Quiet{}, step(next), "settled after " + std::to_string(rows) + " rows");
  }

  void notchesFollowTheRows() {
    g_where = "rows per notch";
    PageScroller slow = started();
    grow(slow, 10, 510, kMaxNotches);
    PageScroller usual = started();
    grow(usual, 50, 550, 4);
    grow(usual, 200, 750, 4);
    PageScroller fast = started();
    grow(fast, 300, 800, 1);
  }

  void theEndOfThePage() {
    g_where = "end of the page";
    PageScroller scroller = started();
    grow(scroller, 50, 550, 4);
    expect(scroller, Picture{Same{}, 550}, kNothing, "a picture without movement");
    expect(scroller, Quiet{}, again(4), "nothing moved");
    expect(scroller, Quiet{}, end(Reason::PageEnd), "still nothing");
    expect(scroller, Quiet{}, kNothing, "a late timer");
    expect(scroller, Picture{Grew{40, Edge::End}, 590}, kNothing, "a late picture");

    PageScroller late = started();
    expect(late, Quiet{}, again(1), "nothing moved yet");
    grow(late, 80, 580, 2);

    g_where = "pictures changed and joined nothing";
    PageScroller short_ = started();
    grow(short_, 50, 550, 4);
    expect(short_, Picture{Same{.changed = true}, 550}, kNothing, "changed where it is");
    expect(short_, Quiet{}, again(4), "nothing moved");
    expect(short_, Picture{Same{.changed = true}, 550}, kNothing, "changed again");
    expect(short_, Quiet{}, end(Reason::Lost), "not said to be the end");

    g_where = "changed, then told again as it is";
    PageScroller told = started();
    grow(told, 50, 550, 4);
    expect(told, Picture{Same{.changed = true}, 550}, kNothing, "changed where it is");
    expect(told, Quiet{}, again(4), "nothing moved");
    expect(told, Picture{Same{}, 550}, kNothing, "the same picture again");
    expect(told, Quiet{}, end(Reason::Lost), "still not said to be the end");

    g_where = "changed, then the page went on";
    PageScroller on = started();
    grow(on, 50, 550, 4);
    expect(on, Picture{Same{.changed = true}, 550}, kNothing, "changed where it is");
    grow(on, 100, 650, 4);
    expect(on, Quiet{}, again(4), "nothing moved");
    expect(on, Quiet{}, end(Reason::PageEnd), "the end");
  }

  void aLostPage() {
    g_where = "lost, found again";
    PageScroller scroller = started();
    grow(scroller, 50, 550, 4);
    expect(scroller, Picture{Lost{}, 550}, rearm(), "lost");
    expect(scroller, Quiet{}, step(-1), "one notch back");
    expect(scroller, Picture{Seen{100}, 550}, rearm(), "found");
    expect(scroller, Quiet{}, step(2), "half as many");
    grow(scroller, 100, 650, 2);

    g_where = "lost, back where the page was";
    PageScroller home = started();
    grow(home, 50, 550, 4);
    expect(home, Picture{Lost{}, 550}, rearm(), "lost");
    expect(home, Quiet{}, step(-1), "one notch back");
    expect(home, Picture{Same{}, 550}, rearm(), "the view of the last placed picture");
    expect(home, Quiet{}, step(2), "half as many");

    g_where = "lost for good";
    PageScroller gone = started();
    grow(gone, 50, 550, 4);
    expect(gone, Picture{Lost{}, 550}, rearm(), "lost");
    for (int back = 0; back < 4; ++back) {
      expect(gone, Quiet{}, step(-1), "back " + std::to_string(back));
    }
    expect(gone, Quiet{}, end(Reason::Lost), "all of the step was taken back");

    g_where = "lost at one notch";
    PageScroller jumpy = started();
    for (int round = 0; round < 3; ++round) {
      expect(jumpy, Picture{Lost{}, 500}, rearm(), "lost");
      expect(jumpy, Quiet{}, step(-1), "back");
      expect(jumpy, Picture{Seen{0}, 500}, rearm(), "found");
      const auto next = round == 0 ? step(2) : round == 1 ? step(1) : end(Reason::Lost);
      expect(jumpy, Quiet{}, next, "after round " + std::to_string(round));
    }

    g_where = "lost at one notch, joined at two";
    PageScroller past = started();
    expect(past, Picture{Lost{}, 500}, rearm(), "lost");
    expect(past, Quiet{}, step(-1), "back");
    expect(past, Picture{Same{}, 500}, rearm(), "the view of the last placed picture");
    expect(past, Quiet{}, step(2), "not the step that was lost");
    expect(past, Picture{Grew{300, Edge::End}, 800}, rearm(), "joined");
    expect(past, Quiet{}, step(1), "on by single notches");
  }

  void theOtherEnds() {
    g_where = "other ends";
    PageScroller full = started();
    expect(full, Picture{Full{}, 500}, end(Reason::Full), "full");
    PageScroller gone = started();
    expect(gone, Gone{}, end(Reason::Gone), "gone");
    PageScroller stopped = started();
    expect(stopped, Stop{}, end(Reason::Stopped), "stop");
    expect(stopped, Gone{}, kNothing, "gone after the end");
    expect(stopped, Stop{}, kNothing, "stop after the end");
    expect(stopped, page_scroller::Started{}, step(1), "started again");
    expect(stopped, page_scroller::Started{}, kNothing, "a second start");
  }

  void onlyMovementHoldsAStepOpen() {
    g_where = "an area that never rests";
    PageScroller scroller = started();
    for (int picture = 0; picture < kMaxPictures; ++picture) {
      expect(scroller, Picture{Lost{}, 500}, rearm(), "picture " + std::to_string(picture));
    }
    expect(scroller, Picture{Lost{}, 500}, kNothing, "one picture too many");

    g_where = "a page that grows at its start";
    PageScroller upward = started();
    expect(upward, Picture{Grew{30, Edge::Start}, 530}, rearm(), "grew upward");
    expect(upward, Quiet{}, again(1), "a move up is no move down");
    grow(upward, 80, 610, 2);
  }

  void thePointStaysClearOfOurSurfaces() {
    g_where = "the point";
    const LogicalRect area{.x = 100, .y = 100, .width = 600, .height = 400};
    const LogicalRect beside{.x = 764, .y = 0, .width = 232, .height = 544};
    const LogicalRect low{.x = 420, .y = 456, .width = 120, .height = 32};
    check(scrollPoint(area, beside, low) == Point{400, 300}, "the middle");
    const LogicalRect inside{.x = 300, .y = 0, .width = 388, .height = 544};
    const Point left = scrollPoint(area, inside, low);
    check(left.y == 300 && left.x >= area.x && left.x < inside.x, "left of a panel inside the area");
    const LogicalRect onTheMiddle{.x = 340, .y = 280, .width = 120, .height = 40};
    const Point clear = scrollPoint(area, beside, onTheMiddle);
    check(
        (clear.x == 400 && (clear.y == 190 || clear.y == 410))
            || (clear.y == 300 && (clear.x == 220 || clear.x == 580)),
        "beside a button on the middle"
    );
    const LogicalRect over{.x = 0, .y = 0, .width = 900, .height = 600};
    check(scrollPoint(area, over, low) == Point{400, 300}, "nothing is clear");
  }

  // What the area shows and what a stitcher makes of it.
  struct World {
    std::mt19937 rng;
    int area = 0;
    int length = 0;
    int notchRows = 0;
    int lostChance = 0; // in percent
    bool video = false;
    int growths = 0;
    int top = 0;
    int known = 0;  // rows of the stitched page
    int placed = 0; // the view's top at the last picture that was placed

    int roll(int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); }

    Picture look() {
      if (video || roll(1, 100) <= lostChance) {
        return {Lost{}, known};
      }
      if (top == placed) {
        return {Same{}, known};
      }
      if (top + area <= known) {
        placed = top;
        return {Seen{top}, known};
      }
      if (top > known - 20) {
        return {Lost{}, known};
      }
      const int rows = top + area - known;
      known += rows;
      placed = top;
      return {Grew{rows, Edge::End}, known};
    }

    void turn(int notches) {
      top = std::clamp(top + notches * notchRows, 0, length - area);
      if (growths > 0 && top == length - area) {
        --growths;
        length += roll(area / 4, area * 3);
      }
    }
  };

  void run(unsigned seed) {
    g_where = "seed " + std::to_string(seed);
    World world{.rng = std::mt19937(seed)};
    world.area = world.roll(60, 900);
    world.length = world.area + world.roll(0, 12000);
    world.notchRows = world.roll(1, world.roll(0, 9) == 0 ? world.area * 2 : 200);
    world.lostChance = world.roll(0, 3) == 0 ? world.roll(1, 60) : 0;
    world.video = world.roll(0, 19) == 0;
    world.growths = world.roll(0, 3) == 0 ? world.roll(1, 4) : 0;
    world.known = world.area;

    PageScroller scroller;
    (void)scroller.handle(Picture{page_stitcher::Started{}, world.area});
    Actions actions = scroller.handle(page_scroller::Started{});
    bool armed = false;
    int longest = kMaxNotches;
    int lostStep = 0; // the notches of the last lost step, until the view reaches new ground
    int farthest = 0;
    int start = 0; // where the view was placed when the step was sent
    int sent = 0;
    bool moved = false;
    int steps = 0;
    // Generous: every row by a notch of its own, each sent twice and taken back.
    const int bound = 4 * (world.length + 4 * world.area * 3) + 1000;
    while (steps <= bound) {
      std::optional<Reason> ended;
      for (const Action& action : actions) {
        check(!ended, "an action after End");
        if (const auto* next = std::get_if<Step>(&action)) {
          ++steps;
          check(!armed, "a step while the one before is in flight");
          // No step is longer than a lost one, but for two notches after a loss at one.
          const int most = lostStep == 1 ? 2 : longest;
          check(next->notches == -1 || (next->notches >= 1 && next->notches <= most), "step of " + describe(actions));
          sent = next->notches;
          start = world.placed;
          const int from = world.top;
          world.turn(sent);
          moved = world.top != from;
        } else if (std::holds_alternative<WaitQuiet>(action)) {
          armed = true;
        } else {
          ended = std::get<End>(action).reason;
        }
      }
      if (ended) {
        check(!scroller.running(), "running after End");
        check(scroller.handle(Quiet{}).empty(), "a step from a timer after End");
        check(scroller.handle(world.look()).empty(), "a step from a picture after End");
        check(scroller.handle(Gone{}).empty() && scroller.handle(Stop{}).empty(), "a second End");
        return;
      }
      check(armed, "nothing left to wake the planner");
      if (!armed) {
        return;
      }
      if (world.roll(0, 999) == 0) {
        actions = scroller.handle(world.roll(0, 1) == 0 ? Event{Gone{}} : Event{Stop{}});
        armed = false;
        continue;
      }
      // A page that moved gives pictures, now and then too late for this step; a resting one at most a blinking caret.
      const int pictures = world.video      ? world.roll(100, 200)
          : moved && world.roll(0, 29) != 0 ? world.roll(1, 3)
                                            : world.roll(0, 1);
      bool lost = false;
      for (int picture = 0; picture < pictures; ++picture) {
        const Picture seen = world.look();
        lost = std::holds_alternative<Lost>(seen.outcome);
        for (const Action& action : scroller.handle(seen)) {
          check(std::holds_alternative<WaitQuiet>(action), "a picture did more than restart the timer");
        }
      }
      if (lost && sent > 0) {
        longest = std::min(longest, sent);
        lostStep = sent;
      } else if (sent > 0 && world.placed > std::max(start, farthest)) {
        farthest = world.placed;
        lostStep = 0;
      }
      armed = false;
      actions = scroller.handle(Quiet{});
    }
    check(false, "no end after " + std::to_string(steps) + " steps");
  }

} // namespace

int main() {
  notchesFollowTheRows();
  theEndOfThePage();
  aLostPage();
  theOtherEnds();
  onlyMovementHoldsAStepOpen();
  thePointStaysClearOfOurSurfaces();
  for (unsigned seed = 1; seed <= 20000 && g_failures < 20; ++seed) {
    run(seed);
  }
  if (g_failures != 0) {
    std::println(stderr, "{} failures", g_failures);
    return 1;
  }
  std::println("page scroller: ok");
  return 0;
}
