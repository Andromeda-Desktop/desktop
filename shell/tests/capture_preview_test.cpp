// Model and table tests of the capture preview stack and pinned pictures.
//
// Model: 3000 seeded random runs across all preview and pin events (including stale ids, early/late replies, lock,
// screen removal, eviction, failed saves, and locked pin moves/resizes).
// Invariants after every step:
// - At most kMaxCards (5) cards, unique non-zero ids.
// - No deadline while Held, Dragging, Closing, empty, or when the front card stays until closed (failed save/copy-only).
// - SetTimer/CancelTimer always match transitions of the active Resting deadline.
// - If mode is Dragging(id), id is in cards; if mode is Closing(id), id is cards.front().id.
// - Held always has at least one hold cause (pointer, focus, or menu).
// - A card that failed never ends by itself: only a close, a lock or a sixth card takes it away.
// - Every added card ends (ReleaseCard) at most once, and every card ends once CloseAll/Locked drains the stack.
// - Every pin fits inside its screen, has at least min(kPinMinVisible, side) px visible on screen, keeps its aspect
//   ratio, and a locked pin never moves, resizes, or takes pointer input on its picture.
//
// Table: every mode with every stack event, and every pin lock state with every pin event.
#include "capture/capture_preview.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <map>
#include <print>
#include <random>
#include <set>
#include <string>
#include <variant>
#include <vector>

using namespace capture_preview;

namespace {

  template <class... F> struct Overload : F... {
    using F::operator()...;
  };

  int g_failures = 0;
  std::string g_where;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      if (g_failures <= 25) {
        std::println(stderr, "FAIL {}: {}", g_where, what);
      }
    }
  }

  std::optional<TimeMs> deadlineOf(const Mode& mode) {
    if (const auto* resting = std::get_if<Resting>(&mode)) {
      return resting->deadline;
    }
    return std::nullopt;
  }

  const char* modeName(const Mode& mode) {
    return std::visit(
        Overload{
            [](const Resting& r) { return r.deadline ? "resting" : "resting-open"; },
            [](const Held&) { return "held"; },
            [](const Dragging&) { return "dragging"; },
            [](const Closing&) { return "closing"; },
        },
        mode
    );
  }

  bool hasCard(const State& state, CardId id) {
    return std::ranges::find(state.cards, id, &Card::id) != state.cards.end();
  }

  int visibleSpan(int pos, int len, int screenLen) {
    return std::max(0, std::min(pos + len, screenLen) - std::max(pos, 0));
  }

  void checkInvariants(
      const State& before, const Event& event, const Transition& step,
      const std::map<std::string, Size>& screens, std::set<CardId>& liveCards, std::set<CardId>& endedCards,
      std::set<PinId>& livePins, std::set<PinId>& endedPins, std::optional<TimeMs>& armedTimer
  ) {
    const State& after = step.state;
    check(after.cards.size() <= kMaxCards, std::format("stack holds {} cards (> {})", after.cards.size(), kMaxCards));

    std::set<CardId> seenIds;
    for (const Card& card : after.cards) {
      check(card.id != 0, "card id is 0");
      check(seenIds.insert(card.id).second, std::format("duplicate card id {}", card.id));
    }

    std::visit(
        Overload{
            [&](const Resting& resting) {
              if (after.cards.empty()) {
                check(!resting.deadline.has_value(), "empty stack must not have a deadline");
              } else if (staysUntilClosed(after.cards.front())) {
                check(!resting.deadline.has_value(), "failed front card must stay until closed without a deadline");
              } else {
                check(resting.deadline.has_value(), "resting non-empty stack must have a deadline");
              }
            },
            [&](const Held& held) {
              check(!after.cards.empty(), "empty stack must not be Held");
              check(held.pointer || held.focus || held.menu, "Held without pointer, focus, or menu");
            },
            [&](const Dragging& dragging) {
              check(hasCard(after, dragging.id), std::format("Dragging missing card {}", dragging.id));
            },
            [&](const Closing& closing) {
              check(
                  !after.cards.empty() && after.cards.front().id == closing.id,
                  std::format("Closing card {} is not front", closing.id)
              );
            },
        },
        after.mode
    );

    // Timer effect must keep armedTimer exactly in sync with Resting::deadline.
    for (const Effect& effect : step.effects) {
      std::visit(
          Overload{
              [&](const SetTimer& timer) { armedTimer = timer.deadline; },
              [&](const CancelTimer&) { armedTimer = std::nullopt; },
              [&](const BeginClose& close) {
                check(
                    !after.cards.empty() && after.cards.front().id == close.id,
                    "BeginClose for card that is not front"
                );
              },
              [&](const EndClose&) {
                check(std::holds_alternative<Closing>(before.mode) && !after.cards.empty(), "EndClose with nothing to show");
              },
              [&](const ReleaseCard& release) {
                check(liveCards.erase(release.id) == 1, std::format("ReleaseCard for non-live card {}", release.id));
                check(endedCards.insert(release.id).second, std::format("card {} ended more than once", release.id));
              },
              [&](const DropFullPicture& drop) {
                const auto it = std::ranges::find(after.cards, drop.id, &Card::id);
                check(
                    it != after.cards.end() && std::holds_alternative<FileSaved>(it->file),
                    std::format("DropFullPicture for unsaved card {}", drop.id)
                );
              },
              [&](const MoveStack& move) {
                check(!move.screen.empty() && after.screen == move.screen, "MoveStack disagrees with state.screen");
              },
              [&](const ShowPin& show) {
                check(livePins.insert(show.id).second, std::format("ShowPin twice for {}", show.id));
              },
              [&](const UpdatePin& update) {
                check(livePins.contains(update.id), std::format("UpdatePin for non-live pin {}", update.id));
              },
              [&](const ReleasePin& release) {
                check(livePins.erase(release.id) == 1, std::format("ReleasePin for non-live pin {}", release.id));
                check(endedPins.insert(release.id).second, std::format("pin {} ended more than once", release.id));
              },
          },
          effect
      );
    }

    for (const Card& card : after.cards) {
      if (!hasCard(before, card.id)) {
        check(liveCards.insert(card.id).second, std::format("card {} added twice while live", card.id));
      }
    }
    check(liveCards.size() == after.cards.size(), "liveCards tracking disagrees with state.cards");
    for (const Card& card : after.cards) {
      check(liveCards.contains(card.id), std::format("state card {} missing from liveCards", card.id));
    }

    const std::optional<TimeMs> wantTimer = deadlineOf(after.mode);
    check(armedTimer == wantTimer, "armed timer disagrees with mode deadline");
    if (std::holds_alternative<Held>(after.mode) || std::holds_alternative<Dragging>(after.mode)
        || std::holds_alternative<Closing>(after.mode)) {
      check(!armedTimer.has_value(), "timer armed while held, dragged, or closing");
    }

    // Locked pin never moves or resizes; every pin respects screen bounds, min visible, and aspect ratio.
    std::set<PinId> seenPins;
    for (const Pin& pin : after.pins) {
      check(pin.id != 0, "pin id is 0");
      check(seenPins.insert(pin.id).second, std::format("duplicate pin id {}", pin.id));
      const auto screenIt = screens.find(pin.screen);
      if (screenIt != screens.end()) {
        const Size s = screenIt->second;
        check(pin.size.width >= 1 && pin.size.width <= s.width, "pin width outside screen");
        check(pin.size.height >= 1 && pin.size.height <= s.height, "pin height outside screen");
        const int visX = visibleSpan(pin.place.x, pin.size.width, s.width);
        const int visY = visibleSpan(pin.place.y, pin.size.height, s.height);
        check(visX >= std::min(kPinMinVisible, pin.size.width), "pin has less than 48px visible horizontally");
        check(visY >= std::min(kPinMinVisible, pin.size.height), "pin has less than 48px visible vertically");
        if (pin.size.width > 1 && pin.size.height > 1 && pin.aspect.width > 0 && pin.aspect.height > 0) {
          const double expected = static_cast<double>(pin.aspect.width) / static_cast<double>(pin.aspect.height);
          const double actual = static_cast<double>(pin.size.width) / static_cast<double>(pin.size.height);
          // Account for integer rounding up to 1 px on either axis.
          const double tolerance = std::max(0.08 * expected, (expected + 1.0) / std::max(1, pin.size.height));
          check(
              std::abs(actual - expected) <= tolerance,
              std::format(
                  "pin {} aspect drifted: {}x{} vs {}x{}", pin.id, pin.size.width, pin.size.height, pin.aspect.width,
                  pin.aspect.height
              )
          );
        }
      }
      if (const auto old = std::ranges::find(before.pins, pin.id, &Pin::id); old != before.pins.end() && old->locked
          && old->screen == pin.screen && !std::holds_alternative<ScreenResized>(event)) {
        check(old->place == pin.place, std::format("locked pin {} moved", pin.id));
        check(old->size == pin.size, std::format("locked pin {} resized", pin.id));
      }
      if (pin.locked) {
        check(!pinAcceptsPointer(pin), "locked pin accepts pointer on image");
        check(pinBarShown(pin), "locked pin hides its unlock button");
      }
    }
    check(livePins.size() == after.pins.size(), "livePins tracking disagrees with state.pins");
  }

  // ---- table tests -----------------------------------------------------------------------------------------------

  State sampleModeState(std::size_t index) {
    State s;
    s.screen = "DP-1";
    s.cards = {
        Card{.id = 2, .size = {800, 600}, .copy = {CopyState::Pending, {}}, .file = FilePending{}},
        Card{.id = 1, .size = {640, 480}, .copy = {CopyState::Done, {}}, .file = FileSaved{"/a.png"}},
    };
    switch (index) {
    case 0:
      s.mode = Resting{.deadline = 6000};
      break;
    case 1:
      s.mode = Resting{.deadline = std::nullopt};
      s.cards.front().file = FileFailed{"disk full"};
      break;
    case 2:
      s.mode = Held{.pointer = true, .focus = false, .menu = false};
      break;
    case 3:
      s.mode = Dragging{.id = 2, .focus = false};
      break;
    default:
      s.mode = Closing{.id = 2, .pointer = false, .focus = false};
      break;
    }
    return s;
  }

  void testStackTable() {
    g_where = "table/stack";
    constexpr std::array kNames{"resting", "resting-open", "held", "dragging", "closing"};
    struct Row {
      const char* label;
      Event event;
      std::array<const char*, 5> nextMode;
      std::array<int, 5> cardDelta;
    };
    const std::array rows{
        Row{"added", Added{.id = 3, .size = {100, 100}, .copyWanted = true, .fileWanted = true, .screen = "DP-1", .now = 1000},
            {"resting", "resting", "held", "dragging", "resting"}, {1, 1, 1, 1, -1}},
        Row{"copied", Copied{.id = 2}, {"resting", "resting-open", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"copied-stale", Copied{.id = 99}, {"resting", "resting-open", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"saved", Saved{.id = 2, .path = "/b.png"},
            {"resting", "resting-open", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"failed-copy", Failed{.id = 2, .leg = FailLeg::Copy, .reason = "no clipboard"},
            {"resting", "resting-open", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"failed-file", Failed{.id = 2, .leg = FailLeg::File, .reason = "no space"},
            {"resting-open", "resting-open", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"pointer-in", PointerIn{}, {"held", "held", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"pointer-out", PointerOut{.now = 2000},
            {"resting", "resting-open", "resting", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"focus-in", FocusIn{}, {"held", "held", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"focus-out", FocusOut{.now = 2000},
            {"resting", "resting-open", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"menu-open", MenuOpen{}, {"held", "held", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"menu-close", MenuClose{.now = 2000},
            {"resting", "resting-open", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"drag-start", DragStarted{.id = 2}, {"dragging", "dragging", "dragging", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"drag-cancel", DragEnded{.id = 2, .dropped = false, .now = 3000},
            {"resting", "resting-open", "held", "resting", "closing"}, {0, 0, 0, 0, 0}},
        Row{"drag-drop", DragEnded{.id = 2, .dropped = true, .now = 3000},
            {"resting", "resting-open", "held", "resting", "closing"}, {0, 0, 0, -1, 0}},
        Row{"close-front", Close{.id = 2}, {"resting", "resting", "held", "resting", "closing"}, {-1, -1, -1, -1, 0}},
        Row{"close-back", Close{.id = 1}, {"resting", "resting-open", "held", "dragging", "closing"}, {-1, -1, -1, -1, -1}},
        Row{"close-finished", CloseFinished{.id = 2, .now = 4000},
            {"resting", "resting-open", "held", "dragging", "resting-open"}, {0, 0, 0, 0, -2}},
        Row{"close-all", CloseAll{}, {"resting-open", "resting-open", "resting-open", "resting-open", "resting-open"},
            {-2, -2, -2, -2, -2}},
        Row{"deadline-early", Deadline{.now = 5999},
            {"resting", "resting-open", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"deadline-due", Deadline{.now = 6000},
            {"closing", "resting-open", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"locked", Locked{}, {"resting-open", "resting-open", "resting-open", "resting-open", "resting-open"},
            {-2, -2, -2, -2, -2}},
        Row{"screen-gone", ScreenGone{.output = "DP-1", .focusedScreen = "DP-2", .focusedSize = {1280, 720}},
            {"resting", "resting-open", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
        Row{"file-gone", FileGoneEvent{.id = 1},
            {"resting", "resting-open", "held", "dragging", "closing"}, {0, 0, 0, 0, 0}},
    };
    std::set<std::size_t> covered;
    for (const Row& row : rows) {
      covered.insert(row.event.index());
      for (std::size_t col = 0; col < kNames.size(); ++col) {
        g_where = std::format("table/stack {} @ {}", row.label, kNames[col]);
        const State before = sampleModeState(col);
        const Transition step = transition(before, row.event);
        check(
            std::string(modeName(step.state.mode)) == row.nextMode[col],
            std::format("mode {} != {}", modeName(step.state.mode), row.nextMode[col])
        );
        const int delta = static_cast<int>(step.state.cards.size()) - static_cast<int>(before.cards.size());
        check(delta == row.cardDelta[col], std::format("card delta {} != {}", delta, row.cardDelta[col]));
      }
    }
    // The pin table and the random runs cover the events that only touch pins.
    check(covered.size() == std::variant_size_v<Event> - 8, "stack table missed an event");
  }

  void testPinTable() {
    const Size screen{1280, 720};
    for (const bool locked : {false, true}) {
      State base;
      base.pins.push_back(Pin{
          .id = 7,
          .screen = "DP-1",
          .place = {200, 150},
          .size = {360, 180},
          .aspect = {1600, 800},
          .locked = locked,
      });

      g_where = std::format("table/pin locked={}", locked);
      const auto moved = transition(base, PinMoved{.id = 7, .screen = "DP-1", .place = {1270, 710}, .screenSize = screen});
      if (locked) {
        check(moved.state.pins.front().place == base.pins.front().place, "locked pin moved");
        check(moved.effects.empty(), "locked pin move emitted effect");
      } else {
        check(moved.state.pins.front().place == Point{1280 - kPinMinVisible, 720 - kPinMinVisible}, "unlocked pin clamp");
      }

      const auto resized = transition(
          base, PinResized{.id = 7, .corner = PinCorner::TopLeft, .requested = {500, 250}, .screenSize = screen}
      );
      if (locked) {
        check(resized.state.pins.front().size == base.pins.front().size, "locked pin resized");
        check(resized.effects.empty(), "locked pin resize emitted effect");
      } else {
        check(resized.state.pins.front().size == Size{500, 250}, "unlocked pin resize");
        // TopLeft keeps bottom-right corner anchored: (200+360-500, 150+180-250) = (60, 80).
        check(resized.state.pins.front().place == Point{60, 80}, "unlocked pin top-left anchor");
      }

      const auto toggled = transition(base, PinLockToggled{.id = 7});
      check(toggled.state.pins.front().locked == !locked, "toggle flipped lock");

      const auto hovered = transition(base, PinHover{.id = 7, .inside = true});
      check(hovered.state.pins.front().hovered, "hover set");
      check(pinBarShown(hovered.state.pins.front()), "bar shown on hover");

      const auto focused = transition(base, PinFocus{.id = 7, .focused = true});
      check(focused.state.pins.front().focused, "focus set");
      check(pinBarShown(focused.state.pins.front()), "bar shown on focus");

      const auto gone = transition(
          base, ScreenGone{.output = "DP-1", .focusedScreen = "DP-2", .focusedSize = {1024, 600}}
      );
      check(gone.state.pins.front().screen == "DP-2", "pin followed focused screen when its screen left");

      State rounded = base;
      rounded.pins.front().size = {360, 203};
      rounded.pins.front().aspect = {1280, 720};
      const auto nudged = transition(rounded, PinMoved{.id = 7, .screen = "DP-1", .place = {10, 10}, .screenSize = screen});
      check(nudged.state.pins.front().size == Size{360, 203}, "moving a pin changed its size");
      const auto shrunk = transition(base, ScreenResized{.output = "DP-1", .size = {320, 240}});
      check(shrunk.state.pins.front().size == Size{320, 160}, "pin stayed wider than its screen");
      check(shrunk.effects.size() == 1, "a resized screen updates the pin once");
      const auto same = transition(base, ScreenResized{.output = "DP-1", .size = screen});
      check(same.effects.empty(), "an unchanged pin was updated");

      const auto closed = transition(base, PinClosed{.id = 7});
      check(closed.state.pins.empty(), "pin closed");
      check(closed.effects.size() == 1 && std::holds_alternative<ReleasePin>(closed.effects.front()), "ReleasePin");
    }
  }

  void testSpecificEdgeCases() {
    g_where = "edge/eviction-oldest-first";
    State s;
    for (CardId id = 1; id <= 6; ++id) {
      const auto step = transition(
          std::move(s), Added{.id = id, .size = {100, 100}, .copyWanted = true, .fileWanted = true, .screen = "DP-1", .now = id * 100}
      );
      s = step.state;
      if (id == 6) {
        check(s.cards.size() == kMaxCards, "eviction keeps 5");
        check(s.cards.front().id == 6 && s.cards.back().id == 2, "oldest evicted first");
        check(
            std::ranges::any_of(step.effects, [](const Effect& e) {
              const auto* r = std::get_if<ReleaseCard>(&e);
              return r != nullptr && r->id == 1;
            }),
            "oldest card released"
        );
      }
    }

    g_where = "edge/file-gone";
    s = transition(std::move(s), Saved{.id = 6, .path = "/tmp/6.png"}).state;
    check(std::holds_alternative<FileSaved>(s.cards.front().file), "saved");
    s = transition(std::move(s), FileGoneEvent{.id = 6}).state;
    check(std::holds_alternative<FileGone>(s.cards.front().file), "file gone");

    g_where = "edge/lock-closes-stack-keeps-pins";
    s = transition(
            std::move(s),
            PinAdded{.id = 1, .screen = "DP-1", .place = {10, 10}, .size = {360, 200}, .aspect = {1600, 900}, .screenSize = {1280, 720}}
    ).state;
    s = transition(std::move(s), Locked{}).state;
    check(s.cards.empty() && s.pins.size() == 1, "lock clears stack and keeps pins");

    g_where = "edge/extreme-aspect-pin";
    const Size tall = fitPinSize({360, 3600}, {100, 2000}, {1280, 720});
    check(tall.height == 720 && tall.width == 36, "very tall pin fits screen height with fixed ratio");
    const Size wide = fitPinSize({360, 36}, {4000, 100}, {1280, 720});
    check(wide.width == 1280 && wide.height == 32, "very wide pin fits screen width with fixed ratio");

    g_where = "edge/new-pin-size";
    {
      const Size screen{1280, 720};
      const auto pinned = [&](Size own) { return newPinSize(360, own, screen); };
      check(pinned({1600, 800}) == Size{360, 180}, "a large picture does not pin 360 wide");
      check(pinned({200, 100}) == Size{200, 100}, "a picture narrower than a pin was upscaled");
      check(pinned({1200, 42}) == Size{1200, 42}, "a wide picture does not pin at its own size");
      check(pinned({40, 680}) == Size{40, 680}, "a tall picture does not pin at its own size");
      check(pinned({20, 12}) == Size{20, 12}, "a tiny picture does not pin at its own size");
      check(pinned({4000, 42}) == Size{1280, 13}, "a pin is wider than its screen");

      for (const Size own : {Size{1200, 42}, Size{40, 680}, Size{20, 12}}) {
        State thin = transition(
                         {}, PinAdded{.id = 1, .screen = "DP-1", .place = {10, 10}, .size = pinned(own), .aspect = own, .screenSize = screen}
        ).state;
        check(thin.pins.front().size == own, "adding a thin pin changed its size");
        thin = transition(std::move(thin), PinMoved{.id = 1, .screen = "DP-1", .place = {30, 30}, .screenSize = screen}).state;
        check(thin.pins.front().size == own, "a refit enlarged a thin pin");
        thin = transition(
                   std::move(thin), PinResized{.id = 1, .requested = {1, 1}, .screenSize = screen}
        ).state;
        check(thin.pins.front().size == own, "a resize took a thin pin under its own short side");
      }

      State small = transition(
                        {}, PinAdded{.id = 1, .screen = "DP-1", .place = {10, 10}, .size = pinned({200, 100}), .aspect = {200, 100}, .screenSize = screen}
      ).state;
      small = transition(std::move(small), PinResized{.id = 1, .requested = {1, 1}, .screenSize = screen}).state;
      check(small.pins.front().size == Size{96, 48}, "a resize does not stop at a 48px short side");
      small = transition(std::move(small), PinResized{.id = 1, .requested = {400, 200}, .screenSize = screen}).state;
      check(small.pins.front().size == Size{400, 200}, "the user cannot enlarge a pin");
    }

    g_where = "edge/failed-save-stays-until-closed";
    State failState;
    failState = transition(
                    std::move(failState),
                    Added{.id = 1, .size = {400, 300}, .copyWanted = true, .fileWanted = true, .screen = "DP-1", .now = 0}
    ).state;
    failState = transition(std::move(failState), Copied{.id = 1}).state;
    failState = transition(std::move(failState), Failed{.id = 1, .leg = FailLeg::File, .reason = "No space"}).state;
    check(std::holds_alternative<Resting>(failState.mode) && !std::get<Resting>(failState.mode).deadline, "no deadline");
    const auto afterDeadline = transition(failState, Deadline{.now = 999999});
    check(afterDeadline.state.cards.size() == 1, "failed save card stayed after deadline");
    const auto afterClose = transition(afterDeadline.state, Close{.id = 1});
    const auto afterDone = transition(afterClose.state, CloseFinished{.id = 1, .now = 1000000});
    check(afterDone.state.cards.empty(), "failed save card closes when dismissed");

    const auto shot = [](CardId id, TimeMs now) {
      return Added{.id = id, .size = {200, 200}, .copyWanted = true, .fileWanted = true, .screen = "DP-1", .now = now};
    };
    const auto fades = [](const Transition& step) {
      return std::ranges::any_of(step.effects, [](const Effect& e) { return std::holds_alternative<BeginClose>(e); });
    };
    const auto released = [](const Transition& step) {
      return std::ranges::count_if(step.effects, [](const Effect& e) { return std::holds_alternative<ReleaseCard>(e); });
    };

    g_where = "edge/closing-front-shows-next-at-once";
    State two = transition(transition({}, shot(1, 100)).state, shot(2, 500)).state;
    {
      const auto closedFront = transition(two, Close{.id = 2, .now = 2000});
      check(!fades(closedFront), "closing one card fades the stack out");
      check(closedFront.state.cards.size() == 1 && closedFront.state.cards.front().id == 1, "next card not shown at once");
      check(deadlineOf(closedFront.state.mode) == std::optional<TimeMs>(2000 + kRestMs), "no new deadline for the next card");
      const auto last = transition(closedFront.state, Close{.id = 1, .now = 3000});
      check(fades(last) && last.state.cards.size() == 1, "the last card does not fade");
      check(transition(last.state, CloseFinished{.id = 1, .now = 3200}).state.cards.empty(), "the last card stayed");
    }

    g_where = "edge/closing-front-under-the-pointer";
    {
      const auto next = transition(transition(two, PointerIn{}).state, Close{.id = 2, .now = 2000});
      const auto* held = std::get_if<Held>(&next.state.mode);
      check(held != nullptr && held->pointer && !fades(next), "the pointer does not hold the next card");
      const auto left = transition(next.state, PointerOut{.now = 9000});
      check(deadlineOf(left.state.mode) == std::optional<TimeMs>(9000 + kRestMs), "the next card stays without the pointer");
    }

    g_where = "edge/stack-leaves-together";
    {
      State many;
      for (CardId id = 1; id <= kMaxCards; ++id) {
        many = transition(std::move(many), shot(id, id * 100)).state;
      }
      const TimeMs due = kMaxCards * 100 + kRestMs;
      check(deadlineOf(many.mode) == std::optional<TimeMs>(due), "the last shot does not set the deadline");
      const auto leaving = transition(many, Deadline{.now = due});
      check(fades(leaving), "the stack does not fade");
      const auto gone = transition(leaving.state, CloseFinished{.id = kMaxCards, .now = due + 120});
      check(gone.state.cards.empty() && released(gone) == kMaxCards, "cards stayed after the stack's time");

      const auto fresh = transition(leaving.state, shot(9, due + 50));
      check(fresh.state.cards.size() == 1 && fresh.state.cards.front().id == 9, "a new shot kept cards that were leaving");
      check(deadlineOf(fresh.state.mode) == std::optional<TimeMs>(due + 50 + kRestMs), "a new shot has no time of its own");
    }

    g_where = "edge/failure-behind-comes-forward";
    {
      State mixed = transition(two, Failed{.id = 1, .leg = FailLeg::File, .reason = "No space"}).state;
      const auto due = transition(mixed, Deadline{.now = 500 + kRestMs});
      check(!fades(due) && released(due) == 1, "a failure behind the front card left with the stack");
      check(due.state.cards.size() == 1 && due.state.cards.front().id == 1, "the failed card is not in front");
      check(!deadlineOf(due.state.mode), "the failed card has a deadline");
    }

    // The stack's time runs out, its fade begins, and only then does a save fail.
    const auto lateFailure = [&](CardId failed) {
      const TimeMs due = 500 + kRestMs;
      const auto leaving = transition(two, Deadline{.now = due});
      check(fades(leaving) && leaving.state.cards.size() == 2, "the stack does not begin to fade");
      return transition(leaving.state, Failed{.id = failed, .leg = FailLeg::File, .reason = "No space"}).state;
    };
    const auto stays = [](const State& state, CardId id) {
      return !state.cards.empty() && state.cards.front().id == id && staysUntilClosed(state.cards.front())
          && std::holds_alternative<Resting>(state.mode) && !deadlineOf(state.mode);
    };
    for (const CardId failed : {CardId{1}, CardId{2}}) {
      g_where = std::format("edge/failure-during-the-fade card {}", failed);
      State late = lateFailure(failed);
      late = transition(std::move(late), CloseFinished{.id = 2, .now = 700 + kRestMs}).state;
      check(late.cards.size() == 1 && stays(late, failed), "the failed card left with the stack");
      late = transition(std::move(late), Deadline{.now = 999999}).state;
      check(late.cards.size() == 1 && stays(late, failed), "the failed card left later by itself");
      late = transition(std::move(late), Close{.id = failed, .now = 1000000}).state;
      late = transition(std::move(late), CloseFinished{.id = failed, .now = 1000200}).state;
      check(late.cards.empty(), "the user cannot close the failed card");
    }

    g_where = "edge/failure-during-the-fade new-shot";
    {
      State late = transition(lateFailure(1), shot(3, 600 + kRestMs)).state;
      late = transition(std::move(late), CloseFinished{.id = 2, .now = 700 + kRestMs}).state;
      check(late.cards.size() == 2 && late.cards.front().id == 3 && late.cards.back().id == 1, "a new shot took the failed card's place");
      const TimeMs due = 600 + 2 * kRestMs;
      check(deadlineOf(late.mode) == std::optional<TimeMs>(due), "the new shot has no time of its own");
      late = transition(std::move(late), Deadline{.now = due}).state;
      check(late.cards.size() == 1 && stays(late, 1), "the failed card left with the new shot");
    }

    g_where = "edge/failure-during-the-fade one-card";
    {
      State one = transition(transition({}, shot(1, 0)).state, Deadline{.now = kRestMs}).state;
      one = transition(std::move(one), Failed{.id = 1, .leg = FailLeg::File, .reason = "No space"}).state;
      one = transition(std::move(one), CloseFinished{.id = 1, .now = 200 + kRestMs}).state;
      check(stays(one, 1), "the only card left although its save failed");
    }

    g_where = "edge/failure-during-the-users-close";
    {
      State one = transition(transition({}, shot(1, 0)).state, Close{.id = 1, .now = 100}).state;
      one = transition(std::move(one), Failed{.id = 1, .leg = FailLeg::File, .reason = "No space"}).state;
      check(std::holds_alternative<Closing>(one.mode), "a failure stops the user's close");
      one = transition(std::move(one), CloseFinished{.id = 1, .now = 300}).state;
      check(one.cards.empty(), "a card that the user closed came back");
    }

    g_where = "edge/held-pointer-focus-menu";
    State h;
    h = transition(std::move(h), Added{.id = 1, .size = {200, 200}, .copyWanted = true, .fileWanted = false, .screen = "DP-1", .now = 0}).state;
    h = transition(std::move(h), PointerIn{}).state;
    h = transition(std::move(h), FocusIn{}).state;
    h = transition(std::move(h), MenuOpen{}).state;
    h = transition(std::move(h), PointerOut{.now = 10000}).state;
    check(std::holds_alternative<Held>(h.mode), "still held by focus and menu");
    h = transition(std::move(h), FocusOut{.now = 11000}).state;
    check(std::holds_alternative<Held>(h.mode), "still held by menu");
    h = transition(std::move(h), MenuClose{.now = 12000}).state;
    check(deadlineOf(h.mode) == std::optional<TimeMs>(12000 + kRestMs), "deadline restarts after last hold ends");

    g_where = "edge/new-stack-takes-the-new-screen";
    State where;
    const auto shotOn = [](CardId id, const char* screen) {
      return Added{.id = id, .size = {100, 100}, .copyWanted = true, .fileWanted = true, .screen = screen, .now = 0};
    };
    where = transition(std::move(where), shotOn(1, "DP-1")).state;
    where = transition(std::move(where), shotOn(2, "DP-2")).state;
    check(where.screen == "DP-1", "a stack that is up moved to the newer shot's screen");
    where = transition(std::move(where), CloseAll{}).state;
    where = transition(std::move(where), shotOn(3, "DP-2")).state;
    check(where.screen == "DP-2", "a new stack stayed on the old screen");

    g_where = "edge/saved-after-close-dropped";
    State closed;
    closed = transition(std::move(closed), Added{.id = 1, .size = {100, 100}, .copyWanted = false, .fileWanted = true, .screen = "DP-1", .now = 0}).state;
    closed = transition(std::move(closed), Close{.id = 1}).state;
    closed = transition(std::move(closed), CloseFinished{.id = 1, .now = 200}).state;
    const auto late = transition(closed, Saved{.id = 1, .path = "/late.png"});
    check(late.state == closed && late.effects.empty(), "saved after close dropped");
  }

  // ---- random model test (3000 runs) -----------------------------------------------------------------------------

  void testRandomRuns() {
    constexpr int kRuns = 3000;
    constexpr int kStepsPerRun = 45;
    std::mt19937_64 rng(0xC4974E04ULL);
    const std::array screenList{
        std::pair<std::string, Size>{"DP-1", {1920, 1080}},
        std::pair<std::string, Size>{"HDMI-A-1", {1280, 720}},
        std::pair<std::string, Size>{"eDP-1", {2560, 1600}},
    };
    std::map<std::string, Size> screens;
    for (const auto& [name, size] : screenList) {
      screens.emplace(name, size);
    }

    auto pickInt = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    auto pickBool = [&] { return std::uniform_int_distribution<int>(0, 1)(rng) == 1; };

    for (int run = 0; run < kRuns; ++run) {
      State state;
      std::set<CardId> liveCards;
      std::set<CardId> endedCards;
      std::set<PinId> livePins;
      std::set<PinId> endedPins;
      std::optional<TimeMs> armedTimer;
      CardId nextCard = 1;
      PinId nextPin = 1;
      TimeMs now = 100;
      // The user closes the card that fades; else the stack's time is up.
      bool usersClose = false;

      const auto pickCardId = [&]() -> CardId {
        if (!state.cards.empty() && pickInt(0, 3) != 0) {
          return state.cards[static_cast<std::size_t>(pickInt(0, static_cast<int>(state.cards.size()) - 1))].id;
        }
        return static_cast<CardId>(pickInt(0, static_cast<int>(nextCard + 2)));
      };
      const auto pickPinId = [&]() -> PinId {
        if (!state.pins.empty() && pickInt(0, 3) != 0) {
          return state.pins[static_cast<std::size_t>(pickInt(0, static_cast<int>(state.pins.size()) - 1))].id;
        }
        return static_cast<PinId>(pickInt(0, static_cast<int>(nextPin + 2)));
      };

      const auto apply = [&](const Event& event, int stepIdx) {
        g_where = std::format("run {}/step {}", run, stepIdx);
        const State before = state;
        const Transition result = transition(state, event);
        checkInvariants(before, event, result, screens, liveCards, endedCards, livePins, endedPins, armedTimer);
        const bool closing = std::holds_alternative<Closing>(before.mode);
        if (std::holds_alternative<Deadline>(event) || (closing && !usersClose
            && (std::holds_alternative<CloseFinished>(event) || std::holds_alternative<Added>(event)))) {
          for (const Card& card : before.cards) {
            const bool evicted = std::holds_alternative<Added>(event) && before.cards.size() == kMaxCards
                && card.id == before.cards.back().id;
            check(!staysUntilClosed(card) || evicted || hasCard(result.state, card.id), "a failed card left by itself");
          }
        }
        if (!closing) {
          usersClose = std::holds_alternative<Close>(event);
        }
        state = result.state;
      };

      for (int stepIdx = 0; stepIdx < kStepsPerRun; ++stepIdx) {
        now += static_cast<TimeMs>(pickInt(0, 3500));
        const int kind = pickInt(0, 26);
        switch (kind) {
        case 0:
          apply(
              Added{
                  .id = nextCard++,
                  .size = {pickInt(10, 4000), pickInt(10, 4000)},
                  .copyWanted = pickBool(),
                  .fileWanted = pickBool(),
                  .screen = screenList[static_cast<std::size_t>(pickInt(0, 2))].first,
                  .now = now,
              },
              stepIdx
          );
          break;
        case 1:
          apply(Copied{.id = pickCardId()}, stepIdx);
          break;
        case 2:
          apply(Saved{.id = pickCardId(), .path = std::format("/shots/{}.png", stepIdx)}, stepIdx);
          break;
        case 3:
          apply(Failed{.id = pickCardId(), .leg = pickBool() ? FailLeg::Copy : FailLeg::File, .reason = "err"}, stepIdx);
          break;
        case 4:
          apply(PointerIn{}, stepIdx);
          break;
        case 5:
          apply(PointerOut{.now = now}, stepIdx);
          break;
        case 6:
          apply(FocusIn{}, stepIdx);
          break;
        case 7:
          apply(FocusOut{.now = now}, stepIdx);
          break;
        case 8:
          apply(MenuOpen{}, stepIdx);
          break;
        case 9:
          apply(MenuClose{.now = now}, stepIdx);
          break;
        case 10:
          apply(DragStarted{.id = pickCardId()}, stepIdx);
          break;
        case 11:
          apply(DragEnded{.id = pickCardId(), .dropped = pickBool(), .now = now}, stepIdx);
          break;
        case 12:
          apply(Close{.id = pickCardId(), .now = now}, stepIdx);
          break;
        case 13:
          apply(CloseFinished{.id = pickCardId(), .now = now}, stepIdx);
          break;
        case 14:
          apply(CloseAll{}, stepIdx);
          break;
        case 15:
          apply(Deadline{.now = armedTimer && pickBool() ? *armedTimer : now}, stepIdx);
          break;
        case 16:
          apply(Locked{}, stepIdx);
          break;
        case 17: {
          const auto& gone = screenList[static_cast<std::size_t>(pickInt(0, 2))];
          const auto& target = screenList[static_cast<std::size_t>(pickInt(0, 2))];
          apply(
              ScreenGone{.output = gone.first, .focusedScreen = target.first, .focusedSize = screens.at(target.first)},
              stepIdx
          );
          break;
        }
        case 26: {
          const std::string& name = screenList[static_cast<std::size_t>(pickInt(0, 2))].first;
          screens.at(name) = screenList[static_cast<std::size_t>(pickInt(0, 2))].second;
          apply(ScreenResized{.output = name, .size = screens.at(name)}, stepIdx);
          break;
        }
        case 18:
          apply(FileGoneEvent{.id = pickCardId()}, stepIdx);
          break;
        case 19: {
          const auto& scr = screenList[static_cast<std::size_t>(pickInt(0, 2))];
          apply(
              PinAdded{
                  .id = nextPin++,
                  .screen = scr.first,
                  .place = {pickInt(-2000, 3000), pickInt(-2000, 3000)},
                  .size = {pickInt(10, 1200), pickInt(10, 1200)},
                  .aspect = {pickInt(10, 3840), pickInt(10, 2160)},
                  .screenSize = screens.at(scr.first),
              },
              stepIdx
          );
          break;
        }
        case 20: {
          const auto& scr = screenList[static_cast<std::size_t>(pickInt(0, 2))];
          apply(
              PinMoved{
                  .id = pickPinId(),
                  .screen = scr.first,
                  .place = {pickInt(-2000, 3000), pickInt(-2000, 3000)},
                  .screenSize = screens.at(scr.first),
              },
              stepIdx
          );
          break;
        }
        case 21: {
          const PinId id = pickPinId();
          const auto pinIt = std::ranges::find(state.pins, id, &Pin::id);
          const Size scrSize = pinIt != state.pins.end() ? screens.at(pinIt->screen)
                                                         : screenList[static_cast<std::size_t>(pickInt(0, 2))].second;
          apply(
              PinResized{
                  .id = id,
                  .corner = static_cast<PinCorner>(pickInt(0, 3)),
                  .requested = {pickInt(1, 3000), pickInt(1, 3000)},
                  .screenSize = scrSize,
              },
              stepIdx
          );
          break;
        }
        case 22:
          apply(PinLockToggled{.id = pickPinId()}, stepIdx);
          break;
        case 23:
          apply(PinHover{.id = pickPinId(), .inside = pickBool()}, stepIdx);
          break;
        case 24:
          apply(PinFocus{.id = pickPinId(), .focused = pickBool()}, stepIdx);
          break;
        default:
          apply(PinClosed{.id = pickPinId()}, stepIdx);
          break;
        }
      }

      // Drain the stack: every card ever added must end exactly once.
      apply(CloseAll{}, kStepsPerRun);
      g_where = std::format("run {}/drain", run);
      check(state.cards.empty(), "stack not empty after CloseAll");
      check(liveCards.empty(), "live cards remain after CloseAll");
      check(endedCards.size() == nextCard - 1, std::format("ended {} != added {}", endedCards.size(), nextCard - 1));
    }
  }

} // namespace

int main() {
  testStackTable();
  testPinTable();
  testSpecificEdgeCases();
  testRandomRuns();
  if (g_failures > 0) {
    std::println(stderr, "{} failure(s)", g_failures);
    return 1;
  }
  std::println("capture_preview_test: all checks passed (3000 random runs)");
  return 0;
}
