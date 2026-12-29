#include "settings/key_assist.h"

#include "check.h"

#include <algorithm>
#include <array>
#include <bit>
#include <linux/input-event-codes.h>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

using andromeda::AssistFeature;
using andromeda::AssistKey;
using andromeda::KeyAssist;
using andromeda::KeyAssistAction;
using andromeda::KeyAssistResult;
using andromeda::KeyAssistSettings;
using andromeda::KeyRole;
using andromeda::ToggleCause;

namespace {

  using Kind = KeyAssistAction::Kind;

  KeyRole roleOf(uint32_t code) {
    switch (code) {
    case KEY_LEFTSHIFT:
    case KEY_RIGHTSHIFT:
      return KeyRole::Shift;
    case KEY_LEFTCTRL:
      return KeyRole::Control;
    case KEY_LEFTALT:
      return KeyRole::Alt;
    case KEY_RIGHTALT:
      return KeyRole::AltGr;
    case KEY_LEFTMETA:
    case KEY_RIGHTMETA:
      return KeyRole::Super;
    default:
      return KeyRole::Plain;
    }
  }

  std::string describe(const KeyAssistAction& action) {
    switch (action.kind) {
    case Kind::Press:
      return "+" + std::to_string(action.code);
    case Kind::Release:
      return "-" + std::to_string(action.code);
    case Kind::Motion:
      return "move";
    case Kind::ButtonDown:
      return "down" + std::to_string(action.code);
    case Kind::ButtonUp:
      return "up" + std::to_string(action.code);
    case Kind::Toggle:
      return std::string(action.feature == AssistFeature::StickyKeys ? "sticky" : "slow")
          + (action.enable ? ":on" : ":off")
          + (action.cause == ToggleCause::Chord ? ":chord" : "");
    case Kind::SwitchVt:
      return "vt" + std::to_string(action.code);
    case Kind::Tap:
      return "tap" + std::to_string(action.code);
    }
    return "?";
  }

  std::string describe(const KeyAssistResult& result) {
    std::string text;
    for (const KeyAssistAction& action : result.actions) {
      text += (text.empty() ? "" : " ") + describe(action);
    }
    return text;
  }

  struct Board {
    KeyAssist assist;
    uint64_t now = 1000;

    explicit Board(KeyAssistSettings settings, KeyAssist::TapRuns tapRuns = {}) : assist(std::move(tapRuns)) {
      static_cast<void>(assist.configure(settings));
    }

    std::string down(uint32_t code, bool numLock = false) {
      return describe(assist.event({.source = 1, .code = code, .role = roleOf(code), .numLock = numLock}, true, now));
    }
    std::string up(uint32_t code) {
      return describe(assist.event({.source = 1, .code = code, .role = roleOf(code)}, false, now));
    }
    std::string tap(uint32_t code) {
      const std::string pressed = down(code);
      now += 10;
      const std::string released = up(code);
      now += 10;
      return pressed + "|" + released;
    }
    std::string wait(uint64_t ms) {
      now += ms;
      return describe(assist.expired(now));
    }
  };

  KeyAssistSettings sticky() {
    KeyAssistSettings settings;
    settings.stickyKeys = true;
    return settings;
  }

  // Only Super has a tap bind.
  bool superTapRuns(uint32_t code) { return code == KEY_LEFTMETA; }

  KeyAssistSettings slow() {
    KeyAssistSettings settings;
    settings.slowKeys = true;
    return settings;
  }

  KeyAssistSettings bounce() {
    KeyAssistSettings settings;
    settings.bounceKeys = true;
    return settings;
  }

  KeyAssistSettings mouse() {
    KeyAssistSettings settings;
    settings.mouseKeys = true;
    return settings;
  }

  std::string s(const std::string& sign, uint32_t code) { return sign + std::to_string(code); }
  std::string plus(uint32_t code) { return s("+", code); }
  std::string minus(uint32_t code) { return s("-", code); }

} // namespace

ANDROMEDA_TEST(everythingOffTakesNothing) {
  KeyAssist assist;
  const AssistKey key{.source = 1, .code = KEY_A};
  const KeyAssistResult pressed = assist.event(key, true, 1);
  CHECK(!pressed.taken);
  CHECK(pressed.actions.empty());
  CHECK(!pressed.wake.has_value());
  CHECK(!assist.event(key, false, 2).taken);
  CHECK(assist.idle());
}

ANDROMEDA_TEST(stickyModifierStaysUntilTheNextKeyGoesUp) {
  Board board(sticky());
  CHECK_EQ(board.tap(KEY_LEFTSHIFT), plus(KEY_LEFTSHIFT) + "|");
  CHECK_EQ(board.assist.latched(), 1U);
  CHECK_EQ(board.down(KEY_A), plus(KEY_A));
  CHECK_EQ(board.assist.latched(), 0U);
  CHECK_EQ(board.up(KEY_A), minus(KEY_A) + " " + minus(KEY_LEFTSHIFT));
  CHECK(board.assist.idle());
}

ANDROMEDA_TEST(severalModifiersLatch) {
  Board board(sticky());
  board.tap(KEY_LEFTCTRL);
  board.tap(KEY_LEFTMETA);
  CHECK_EQ(board.assist.latched(), 2U | 16U);
  CHECK_EQ(board.tap(KEY_A), plus(KEY_A) + "|" + minus(KEY_A) + " " + minus(KEY_LEFTMETA) + " " + minus(KEY_LEFTCTRL));
}

ANDROMEDA_TEST(stickyPressedTwiceLocksAndThriceFrees) {
  Board board(sticky());
  board.tap(KEY_LEFTSHIFT);
  CHECK_EQ(board.tap(KEY_LEFTSHIFT), "|");
  CHECK_EQ(board.assist.locked(), 1U);
  CHECK_EQ(board.tap(KEY_A), plus(KEY_A) + "|" + minus(KEY_A));
  CHECK_EQ(board.tap(KEY_LEFTSHIFT), "|" + minus(KEY_LEFTSHIFT));
  CHECK(board.assist.idle());
}

ANDROMEDA_TEST(aSecondLoneTapRunsTheTapBindAndFreesTheModifier) {
  Board board(sticky(), superTapRuns);
  board.tap(KEY_LEFTMETA);
  CHECK_EQ(board.tap(KEY_LEFTMETA), "|" + s("tap", KEY_LEFTMETA) + " " + minus(KEY_LEFTMETA));
  CHECK_EQ(board.assist.latched(), 0U);
  CHECK_EQ(board.assist.locked(), 0U);
  CHECK(board.assist.idle());
  CHECK_EQ(board.tap(KEY_LEFTMETA), plus(KEY_LEFTMETA) + "|");
  CHECK_EQ(board.assist.latched(), 16U);
}

ANDROMEDA_TEST(aModifierWithoutATapBindStillLocksBesideOneThatHasIt) {
  Board board(sticky(), superTapRuns);
  board.tap(KEY_LEFTCTRL);
  CHECK_EQ(board.tap(KEY_LEFTCTRL), "|");
  CHECK_EQ(board.assist.locked(), 2U);
}

ANDROMEDA_TEST(aKeyOrButtonBetweenTwoTapsKeepsTheTapBindShut) {
  Board keys(sticky(), superTapRuns);
  keys.tap(KEY_LEFTMETA);
  for (int press = 0; press < 3; ++press) {
    keys.tap(KEY_LEFTSHIFT);
  }
  CHECK_EQ(keys.tap(KEY_LEFTMETA), "|");
  CHECK_EQ(keys.assist.locked(), 16U);

  Board button(sticky(), superTapRuns);
  button.tap(KEY_LEFTMETA);
  static_cast<void>(button.assist.button(BTN_LEFT, true, button.now));
  static_cast<void>(button.assist.button(BTN_LEFT, false, button.now));
  CHECK_EQ(button.tap(KEY_LEFTMETA), plus(KEY_LEFTMETA) + "|");
  CHECK_EQ(button.assist.latched(), 16U);
}

ANDROMEDA_TEST(theTapBindIsAskedForAtTheSecondTap) {
  bool runs = false;
  Board board(sticky(), [&runs](uint32_t) { return runs; });
  board.tap(KEY_LEFTMETA);
  runs = true;
  CHECK_EQ(board.tap(KEY_LEFTMETA), "|" + s("tap", KEY_LEFTMETA) + " " + minus(KEY_LEFTMETA));
}

ANDROMEDA_TEST(theOtherSuperRunsTheTapBindWithTheLatchedKeyLast) {
  Board board(sticky(), superTapRuns);
  board.tap(KEY_LEFTMETA);
  CHECK_EQ(
      board.tap(KEY_RIGHTMETA),
      plus(KEY_RIGHTMETA) + "|" + s("tap", KEY_LEFTMETA) + " " + minus(KEY_RIGHTMETA) + " " + minus(KEY_LEFTMETA)
  );
  CHECK(board.assist.idle());
}

ANDROMEDA_TEST(theOtherShiftLocksAndGoesUp) {
  Board board(sticky());
  board.tap(KEY_LEFTSHIFT);
  CHECK_EQ(board.tap(KEY_RIGHTSHIFT), plus(KEY_RIGHTSHIFT) + "|" + minus(KEY_RIGHTSHIFT));
  CHECK_EQ(board.assist.locked(), 1U);
}

ANDROMEDA_TEST(aHeldModifierWorksAsWithoutStickyKeys) {
  Board board(sticky());
  CHECK_EQ(board.down(KEY_LEFTCTRL), plus(KEY_LEFTCTRL));
  CHECK_EQ(board.tap(KEY_A), plus(KEY_A) + "|" + minus(KEY_A));
  CHECK_EQ(board.up(KEY_LEFTCTRL), minus(KEY_LEFTCTRL));
  CHECK(board.assist.idle());
}

ANDROMEDA_TEST(twoModifiersHeldTogetherLatchNothing) {
  Board board(sticky());
  board.down(KEY_LEFTALT);
  board.down(KEY_LEFTSHIFT);
  board.up(KEY_LEFTSHIFT);
  CHECK_EQ(board.up(KEY_LEFTALT), minus(KEY_LEFTALT));
  CHECK(board.assist.idle());
}

ANDROMEDA_TEST(aLatchEndsBeforeARollingSecondKey) {
  Board board(sticky());
  board.tap(KEY_LEFTSHIFT);
  board.down(KEY_A);
  CHECK_EQ(board.down(KEY_B), minus(KEY_LEFTSHIFT) + " " + plus(KEY_B));
}

ANDROMEDA_TEST(aLatchEndsWithTheNextPointerButton) {
  Board board(sticky());
  board.tap(KEY_LEFTCTRL);
  CHECK_EQ(describe(board.assist.button(BTN_LEFT, true, board.now)), "");
  CHECK_EQ(describe(board.assist.button(BTN_LEFT, false, board.now)), minus(KEY_LEFTCTRL));
  CHECK(board.assist.idle());
}

ANDROMEDA_TEST(aModifierWithAButtonIsNotAlone) {
  Board board(sticky());
  board.down(KEY_LEFTCTRL);
  static_cast<void>(board.assist.button(BTN_LEFT, true, board.now));
  static_cast<void>(board.assist.button(BTN_LEFT, false, board.now));
  CHECK_EQ(board.up(KEY_LEFTCTRL), minus(KEY_LEFTCTRL));
}

ANDROMEDA_TEST(twoKeysTogetherTurnStickyKeysOffWhenAsked) {
  KeyAssistSettings settings = sticky();
  settings.stickyKeysOffOnChord = true;
  Board board(settings);
  board.tap(KEY_LEFTSHIFT);
  board.down(KEY_A);
  CHECK_EQ(board.down(KEY_B), "sticky:off:chord " + minus(KEY_LEFTSHIFT) + " " + plus(KEY_B));
  CHECK(!board.assist.settings().stickyKeys);
}

ANDROMEDA_TEST(slowKeysCountAfterTheDelay) {
  Board board(slow());
  CHECK_EQ(board.down(KEY_A), "");
  CHECK_EQ(board.wait(499), "");
  CHECK_EQ(board.wait(1), plus(KEY_A));
  CHECK_EQ(board.up(KEY_A), minus(KEY_A));
}

ANDROMEDA_TEST(aShortSlowKeyReachesNobody) {
  Board board(slow());
  CHECK_EQ(board.down(KEY_A), "");
  board.now += 200;
  CHECK_EQ(board.up(KEY_A), "");
  CHECK_EQ(board.wait(1000), "");
  CHECK(board.assist.idle());
}

ANDROMEDA_TEST(aLateLoopStillAcceptsBeforeItReleases) {
  Board board(slow());
  board.down(KEY_A);
  board.now += 700;
  CHECK_EQ(board.up(KEY_A), plus(KEY_A) + " " + minus(KEY_A));
}

ANDROMEDA_TEST(bounceKeysDropAQuickSecondPressAndItsRelease) {
  Board board(bounce());
  CHECK_EQ(board.tap(KEY_A), plus(KEY_A) + "|" + minus(KEY_A));
  board.now += 100;
  CHECK_EQ(board.tap(KEY_A), "|");
  board.now += 400;
  CHECK_EQ(board.tap(KEY_A), plus(KEY_A) + "|" + minus(KEY_A));
  CHECK_EQ(board.tap(KEY_B), plus(KEY_B) + "|" + minus(KEY_B));
}

ANDROMEDA_TEST(mouseKeysMoveFasterTheLongerTheyAreHeld) {
  Board board(mouse());
  const KeyAssistResult first =
      board.assist.event({.source = 1, .code = KEY_KP6, .role = KeyRole::Plain}, true, board.now);
  CHECK(first.taken);
  CHECK_EQ(first.actions.size(), 1U);
  CHECK_EQ(first.actions.front().dx, 2.0);
  CHECK_EQ(first.actions.front().dy, 0.0);
  CHECK(first.wake == board.now + 16);
  board.now += 16;
  const double early = board.assist.expired(board.now).actions.at(0).dx;
  double late = 0;
  for (int i = 0; i < 100; ++i) {
    board.now += 16;
    late = board.assist.expired(board.now).actions.at(0).dx;
  }
  CHECK(late > 4 * early);
  CHECK_EQ(late, 0.5 * 1600.0 * 16 / 1000);
  board.up(KEY_KP6);
  CHECK_EQ(board.wait(100), "");
  CHECK(!board.assist.expired(board.now).wake.has_value());
}

ANDROMEDA_TEST(mouseKeysClickChooseHoldAndLetGo) {
  Board board(mouse());
  const std::string left = std::to_string(BTN_LEFT);
  const std::string right = std::to_string(BTN_RIGHT);
  CHECK_EQ(board.tap(KEY_KP5), "down" + left + "|up" + left);
  board.tap(KEY_KPMINUS);
  CHECK_EQ(board.tap(KEY_KPPLUS), "down" + right + " up" + right + " down" + right + " up" + right + "|");
  CHECK_EQ(board.tap(KEY_KP0), "down" + right + "|");
  CHECK_EQ(board.tap(KEY_KPDOT), "up" + right + "|");
  CHECK(board.assist.idle());
}

ANDROMEDA_TEST(numLockGivesTheKeypadBack) {
  Board board(mouse());
  CHECK_EQ(board.down(KEY_KP5, true), plus(KEY_KP5));
  CHECK_EQ(board.up(KEY_KP5), minus(KEY_KP5));
}

ANDROMEDA_TEST(aMouseKeyClickTakesTheLatch) {
  KeyAssistSettings settings = sticky();
  settings.mouseKeys = true;
  Board board(settings);
  board.tap(KEY_LEFTCTRL);
  const std::string left = std::to_string(BTN_LEFT);
  CHECK_EQ(board.tap(KEY_KP8), "move|");
  CHECK_EQ(board.assist.latched(), 2U);
  CHECK_EQ(board.tap(KEY_KP5), "down" + left + "|up" + left + " " + minus(KEY_LEFTCTRL));
}

ANDROMEDA_TEST(fiveShiftPressesToggleStickyKeys) {
  Board board(KeyAssistSettings{});
  for (int i = 0; i < 4; ++i) {
    CHECK_EQ(board.tap(KEY_LEFTSHIFT), "|");
  }
  CHECK_EQ(board.tap(KEY_RIGHTSHIFT), "|sticky:on");
}

ANDROMEDA_TEST(anotherKeyOrSlowTapsBreakTheFiveShifts) {
  Board board(KeyAssistSettings{});
  for (int i = 0; i < 4; ++i) {
    board.tap(KEY_LEFTSHIFT);
  }
  board.tap(KEY_A);
  CHECK_EQ(board.tap(KEY_LEFTSHIFT), "|");
  for (int i = 0; i < 4; ++i) {
    board.now += 800;
    CHECK_EQ(board.tap(KEY_LEFTSHIFT), "|");
  }
}

ANDROMEDA_TEST(rightShiftHeldTogglesSlowKeys) {
  Board board(KeyAssistSettings{});
  board.down(KEY_RIGHTSHIFT);
  CHECK_EQ(board.wait(7999), "");
  CHECK_EQ(board.wait(1), "slow:on");
  CHECK_EQ(board.wait(10000), "");
}

ANDROMEDA_TEST(rightShiftWithAKeyTogglesNothing) {
  Board board(KeyAssistSettings{});
  board.down(KEY_RIGHTSHIFT);
  board.tap(KEY_A);
  CHECK_EQ(board.wait(9000), "");
}

ANDROMEDA_TEST(otherInputBreaksTheFiveShifts) {
  Board board(KeyAssistSettings{});
  for (int i = 0; i < 4; ++i) {
    board.tap(KEY_LEFTSHIFT);
  }
  board.assist.interrupt();
  CHECK_EQ(board.tap(KEY_LEFTSHIFT), "|");
}

ANDROMEDA_TEST(otherInputEndsTheRightShiftHold) {
  Board board(KeyAssistSettings{});
  board.down(KEY_RIGHTSHIFT);
  board.assist.interrupt();
  CHECK_EQ(board.wait(8000), "");
}

ANDROMEDA_TEST(shiftHeldOverOtherInputDoesNotLatch) {
  Board board(sticky());
  board.down(KEY_LEFTSHIFT);
  board.assist.interrupt();
  CHECK_EQ(board.up(KEY_LEFTSHIFT), minus(KEY_LEFTSHIFT));
  CHECK_EQ(board.assist.latched(), 0U);
}

ANDROMEDA_TEST(theVtSwitchDoesNotWaitForSlowKeys) {
  Board board(slow());
  board.down(KEY_LEFTCTRL);
  board.down(KEY_LEFTALT);
  CHECK_EQ(board.down(KEY_F2), "vt2");
  CHECK_EQ(board.wait(1000), "");
  CHECK_EQ(board.up(KEY_F2), "");
}

ANDROMEDA_TEST(turningStickyKeysOffReleasesWhatIsLatched) {
  Board board(sticky());
  board.tap(KEY_LEFTSHIFT);
  board.tap(KEY_LEFTCTRL);
  board.tap(KEY_LEFTCTRL);
  CHECK_EQ(describe(board.assist.configure({})), minus(KEY_LEFTCTRL) + " " + minus(KEY_LEFTSHIFT));
  CHECK(board.assist.idle());
}

ANDROMEDA_TEST(aHeldChordStaysTogetherAfterItTurnedStickyKeysOff) {
  KeyAssistSettings settings = sticky();
  settings.stickyKeysOffOnChord = true;
  Board board(settings);
  board.down(KEY_LEFTCTRL);
  board.tap(KEY_X);
  CHECK(!board.assist.settings().stickyKeys);
  CHECK_EQ(board.tap(KEY_C), plus(KEY_C) + "|" + minus(KEY_C));
  CHECK_EQ(board.up(KEY_LEFTCTRL), minus(KEY_LEFTCTRL));
  CHECK_EQ(board.down(KEY_A), "");
}

ANDROMEDA_TEST(aModifierHeldWhileAFeatureComesOnKeepsItsKeys) {
  Board board({});
  board.down(KEY_LEFTSHIFT);
  CHECK_EQ(describe(board.assist.configure(sticky())), "");
  CHECK_EQ(board.down(KEY_A), "");
  CHECK_EQ(board.up(KEY_A), "");
  CHECK_EQ(board.up(KEY_LEFTSHIFT), "");
  CHECK_EQ(board.down(KEY_B), plus(KEY_B));
}

ANDROMEDA_TEST(turningStickyKeysOffLeavesAUsedLatchWithItsKey) {
  Board board(sticky());
  board.tap(KEY_LEFTCTRL);
  board.down(KEY_A);
  CHECK_EQ(describe(board.assist.configure({})), "");
  CHECK_EQ(board.up(KEY_A), minus(KEY_A) + " " + minus(KEY_LEFTCTRL));
  CHECK(board.assist.idle());
}

ANDROMEDA_TEST(turningSlowKeysOffDropsAWaitingKey) {
  Board board(slow());
  board.down(KEY_A);
  CHECK_EQ(describe(board.assist.configure({})), "");
  CHECK_EQ(board.wait(1000), "");
  const KeyAssistResult released = board.assist.event({.source = 1, .code = KEY_A}, false, board.now);
  CHECK(released.taken);
  CHECK(released.actions.empty());
}

ANDROMEDA_TEST(anUnpluggedKeyboardLeavesNothingBehind) {
  Board board(sticky());
  board.down(KEY_A);
  board.down(KEY_B);
  board.up(KEY_B);
  CHECK_EQ(describe(board.assist.removeSource(1)), minus(KEY_A));
  CHECK(board.assist.idle());
}

ANDROMEDA_TEST(twoKeyboardsHoldingOneKeyReleaseItOnce) {
  Board board(sticky());
  const AssistKey first{.source = 1, .code = KEY_A};
  const AssistKey second{.source = 2, .code = KEY_A};
  CHECK_EQ(describe(board.assist.event(first, true, 1)), plus(KEY_A));
  CHECK_EQ(describe(board.assist.event(second, true, 2)), "");
  CHECK_EQ(describe(board.assist.event(first, false, 3)), "");
  CHECK_EQ(describe(board.assist.event(second, false, 4)), minus(KEY_A));
}

namespace {

  // Random typing, settings changes and faults. The model knows only what went in and what came out.
  struct World {
    using Physical = std::pair<uintptr_t, uint32_t>;
    struct Held {
      uint64_t since = 0;
      bool taken = false;
      uint64_t slowDelay = 0; // slow keys' delay when it went down; 0 with slow keys off
      bool sent = false;       // its own press went out, so bounce keys measure from its release
      bool reset = false;      // a reset or VT switch made the filter forget a key on the direct path
      bool alone = false;      // nothing else was down when it went down, or went down since
    };

    // A modifier held on the direct path keeps the keys after it there; a key the filter holds down keeps them with it.
    [[nodiscard]] bool takesNextKey() const {
      const bool directModifier = out.empty() && std::ranges::any_of(physical, [](const auto& entry) {
                                    return !entry.second.taken
                                        && !entry.second.reset
                                        && roleOf(entry.first.second) != KeyRole::Plain;
                                  });
      return !directModifier && (settings.filtering() || !out.empty());
    }

    void forgetDirect() {
      for (auto& [key, held] : physical) {
        held.reset = held.reset || !held.taken;
      }
    }

    // Marks the only key with this code as the one that sent it; with two keyboards on it, neither is told apart.
    void credit(uint32_t code) {
      Held* only = nullptr;
      int count = 0;
      for (auto& [key, held] : physical) {
        if (key.second == code && held.taken) {
          only = &held;
          ++count;
        }
      }
      if (count == 1) {
        only->sent = true;
      }
    }

    void dropSent() {
      released.clear();
      for (auto& [key, held] : physical) {
        held.sent = false;
      }
    }

    // Modifiers that have a tap bind.
    static bool hasTapBind(uint32_t code) { return roleOf(code) == KeyRole::Super || roleOf(code) == KeyRole::Alt; }

    std::mt19937 random;
    KeyAssist assist{hasTapBind};
    std::optional<KeyRole> tapped;  // its lone tap is the last thing that happened
    std::optional<KeyRole> mayTap;  // the release in hand may run this modifier's tap bind
    std::optional<uint32_t> ranTap; // the key whose tap bind the result in hand ran
    int taps = 0;
    KeyAssistSettings settings;
    uint64_t now = 10000;
    std::map<Physical, Held> physical;
    std::optional<std::pair<const Physical, Held>> leaving;
    std::set<uint32_t> buttons;
    std::set<uint32_t> out;
    uint32_t mouseButton = 0;
    std::map<Physical, uint64_t> released; // last release of a key, while bounce keys stayed on
    int failures = 0;
    uint32_t seed = 0;
    int step = 0;

    explicit World(uint32_t seed) : random(seed), seed(seed) {}

    uint32_t pick(uint32_t bound) { return random() % bound; }
    bool chance(uint32_t percent) { return pick(100) < percent; }

    void require(bool ok, const char* rule) {
      if (!ok && failures++ == 0) {
        std::println(stderr, "  seed {} step {}: {}", seed, step, rule);
        ++andromeda::test::failureCount();
      }
    }

    void apply(const KeyAssistResult& result) {
      for (const KeyAssistAction& action : result.actions) {
        switch (action.kind) {
        case Kind::Press: {
          require(!out.contains(action.code), "a key that is down is pressed again");
          out.insert(action.code);
          if (tapped != roleOf(action.code)) {
            tapped.reset();
          }
          const auto explains = [this, &action](const std::pair<const Physical, Held>& entry) {
            return entry.first.second == action.code && entry.second.taken
                && now >= entry.second.since + entry.second.slowDelay;
          };
          require(
              std::ranges::any_of(physical, explains) || (leaving.has_value() && explains(*leaving)),
              "a key went down that no hand held long enough"
          );
          credit(action.code);
          break;
        }
        case Kind::Release:
          require(out.erase(action.code) == 1, "a key that is up is released");
          break;
        case Kind::Motion:
          require(settings.mouseKeys, "the pointer moved without mouse keys");
          break;
        case Kind::ButtonDown:
          require(settings.mouseKeys, "a button went down without mouse keys");
          require(mouseButton == 0, "the mouse keys button is pressed twice");
          mouseButton = action.code;
          tapped.reset();
          break;
        case Kind::ButtonUp:
          require(mouseButton == action.code, "a mouse keys button that is up is released");
          mouseButton = 0;
          break;
        case Kind::Toggle:
        case Kind::SwitchVt:
          break;
        case Kind::Tap:
          require(hasTapBind(action.code), "a modifier without a tap bind ran one");
          require(
              mayTap == roleOf(action.code) && tapped == roleOf(action.code),
              "a tap bind ran that two lone taps did not ask for"
          );
          require(out.contains(action.code), "a tap bind ran for a key that is not down");
          ranTap = action.code;
          tapped.reset();
          ++taps;
          break;
        }
      }
      if (assist.settings().stickyKeys != settings.stickyKeys) {
        settings.stickyKeys = assist.settings().stickyKeys; // two keys together turned them off
      }
      checkState(result);
      if (ranTap.has_value()) {
        const KeyRole role = roleOf(*std::exchange(ranTap, std::nullopt));
        const uint32_t bit = 1U << (static_cast<uint32_t>(role) - 1);
        require(((assist.latched() | assist.locked()) & bit) == 0, "a modifier sticks after its tap bind");
        require(
            std::ranges::none_of(out, [role](uint32_t code) { return roleOf(code) == role; }),
            "a modifier is down after its tap bind"
        );
      }
      for (const KeyAssistAction& action : result.actions) {
        if (action.kind == Kind::Toggle && action.cause == ToggleCause::Shortcut && chance(80)) {
          (action.feature == AssistFeature::StickyKeys ? settings.stickyKeys : settings.slowKeys) = action.enable;
          configure();
        }
      }
    }

    void checkState(const KeyAssistResult& result) {
      std::set<uint32_t> handsOn;
      for (const auto& [key, held] : physical) {
        if (held.taken) {
          handsOn.insert(key.second);
        }
      }
      const uint32_t sticking = assist.latched() | assist.locked();
      require((assist.latched() & assist.locked()) == 0, "a modifier is latched and locked");
      if (!settings.stickyKeys) {
        require(sticking == 0, "a modifier sticks without sticky keys");
        // A latch already spent stays down until the key or button that used it goes up.
        const bool spending = !handsOn.empty() || !buttons.empty() || mouseButton != 0;
        for (const uint32_t code : out) {
          require(
              handsOn.contains(code) || (roleOf(code) != KeyRole::Plain && spending),
              "without sticky keys a key is down that no hand holds"
          );
        }
      }
      uint32_t covered = 0;
      for (const uint32_t code : out) {
        const KeyRole role = roleOf(code);
        const uint32_t bit = role == KeyRole::Plain ? 0U : 1U << (static_cast<uint32_t>(role) - 1);
        covered |= bit;
        // A button the mouse keys hold keeps the latch it used until it goes up.
        if (handsOn.empty() && buttons.empty() && mouseButton == 0) {
          require((sticking & bit) != 0, "all keys are up and something is down that is not latched or locked");
        }
      }
      require((sticking & ~covered) == 0, "a latched or locked modifier is not down");
      if (handsOn.empty()) {
        require(mouseButton == 0 || settings.mouseKeys, "the mouse keys button outlived mouse keys");
      }
      if (assist.idle()) {
        require(out.empty() && mouseButton == 0, "idle with something down");
      }
      bool waiting = false;
      for (const auto& [key, held] : physical) {
        waiting = waiting || held.taken;
      }
      if (!waiting && !settings.accessibilityShortcuts) {
        require(!result.wake.has_value(), "a timer runs with no key down");
      }
    }

    void configure() {
      if (!settings.bounceKeys) {
        released.clear();
      }
      apply(assist.configure(settings));
    }

    AssistKey keyFor(const Physical& key, bool numLock) {
      return {.source = key.first, .code = key.second, .role = roleOf(key.second), .numLock = numLock};
    }

    void keyDown(const Physical& key) {
      const bool filtering = takesNextKey();
      const bool alone = physical.empty() && buttons.empty() && mouseButton == 0;
      for (auto& [other, held] : physical) {
        held.alone = false;
      }
      if (!filtering) {
        tapped.reset();
      }
      // The press is emitted from inside event(), so the model holds the key first.
      physical[key] = {
          .since = now,
          .taken = filtering,
          .slowDelay = settings.slowKeys ? static_cast<uint64_t>(settings.slowKeysDelayMs) : 0,
          .alone = alone,
      };
      const bool wasOut = out.contains(key.second);
      const auto last = released.find(key);
      const bool bouncing = settings.bounceKeys
          && !settings.slowKeys
          && last != released.end()
          && now < last->second + static_cast<uint64_t>(settings.bounceKeysDelayMs);
      const KeyAssistResult result = assist.event(keyFor(key, chance(10)), true, now);
      const bool switched = std::ranges::any_of(result.actions, [](const KeyAssistAction& action) {
        return action.kind == Kind::SwitchVt;
      });
      require(result.taken == filtering, "the filter took a key it should not, or let one pass");
      if (bouncing && !wasOut && !switched) {
        require(
            std::ranges::none_of(
                result.actions,
                [&key](const KeyAssistAction& action) {
                  return action.kind == Kind::Press && action.code == key.second;
                }
            ),
            "a bounced key went down"
        );
      }
      if (switched) {
        dropSent();
        forgetDirect();
      }
      apply(result);
    }

    void keyUp(Physical key) {
      const Held held = physical.at(key);
      physical.erase(key);
      const KeyRole role = roleOf(key.second);
      const bool loneTap = settings.stickyKeys && held.taken && held.alone && role != KeyRole::Plain;
      mayTap = loneTap ? std::optional(role) : std::nullopt;
      const KeyAssistResult result = assist.event(keyFor(key, false), false, now);
      require(result.taken == held.taken, "a release took another path than its press");
      if (settings.bounceKeys && held.sent) {
        released[key] = now;
      }
      // A late loop accepts a slow key inside the call that releases it.
      leaving.emplace(key, held);
      const int before = taps;
      apply(result);
      leaving.reset();
      mayTap.reset();
      if (loneTap && taps == before) {
        tapped = role;
      }
    }

    Physical randomKey() {
      static constexpr std::array<uint32_t, 16> kCodes{
          KEY_LEFTSHIFT, KEY_RIGHTSHIFT, KEY_LEFTCTRL, KEY_LEFTALT,   KEY_RIGHTALT, KEY_LEFTMETA,
          KEY_A,         KEY_B,          KEY_F2,       KEY_KP8,       KEY_KP5,      KEY_KP0,
          KEY_KPDOT,     KEY_KPPLUS,     KEY_KPMINUS,  KEY_KPASTERISK,
      };
      return {1 + pick(2), kCodes[pick(kCodes.size())]};
    }

    void changeSettings() {
      switch (pick(9)) {
      case 0:
        settings.stickyKeys = !settings.stickyKeys;
        break;
      case 1:
        settings.slowKeys = !settings.slowKeys;
        break;
      case 2:
        settings.bounceKeys = !settings.bounceKeys;
        break;
      case 3:
        settings.mouseKeys = !settings.mouseKeys;
        break;
      case 4:
        settings.stickyKeysOffOnChord = !settings.stickyKeysOffOnChord;
        break;
      case 5:
        settings.accessibilityShortcuts = !settings.accessibilityShortcuts;
        break;
      case 6:
        settings.slowKeysDelayMs = 100 + static_cast<int>(pick(1901));
        break;
      case 7:
        settings.bounceKeysDelayMs = 50 + static_cast<int>(pick(951));
        released.clear(); // a release older than the old delay is forgotten
        break;
      default:
        settings = {};
        break;
      }
      configure();
    }

    void advance() {
      const uint32_t roll = pick(100);
      now += roll < 60 ? pick(40) : roll < 90 ? pick(700) : roll < 97 ? pick(3000) : 9000;
      apply(assist.expired(now));
    }

    void act() {
      const uint32_t roll = pick(100);
      if (roll < 30) {
        const Physical key = randomKey();
        if (!physical.contains(key)) {
          keyDown(key);
        }
      } else if (roll < 58) {
        if (!physical.empty()) {
          auto it = physical.begin();
          std::advance(it, pick(static_cast<uint32_t>(physical.size())));
          keyUp(it->first);
        }
      } else if (roll < 63) {
        const uint32_t button = BTN_LEFT + pick(2);
        const bool down = !buttons.contains(button);
        if (down) {
          buttons.insert(button);
          tapped.reset();
          for (auto& [key, held] : physical) {
            held.alone = false;
          }
        } else {
          buttons.erase(button);
        }
        apply(assist.button(button, down, now));
      } else if (roll < 70) {
        changeSettings();
      } else if (roll < 72) {
        dropSent();
        forgetDirect();
        buttons.clear();
        apply(assist.reset());
        require(out.empty() && mouseButton == 0, "reset left something down");
      } else if (roll < 75) {
        const uintptr_t source = 1 + pick(2);
        std::erase_if(physical, [source](const auto& entry) { return entry.first.first == source; });
        std::erase_if(released, [source](const auto& entry) { return entry.first.first == source; });
        apply(assist.removeSource(source));
      } else if (roll < 77) {
        if (!physical.empty()) {
          const Physical key = physical.begin()->first;
          const Held held = physical.begin()->second;
          physical.erase(physical.begin());
          released.erase(key);
          const KeyAssistResult result = assist.lost(key.first, key.second);
          require(result.taken == held.taken, "a lost key took another path than its press");
          apply(result);
        }
      } else {
        advance();
      }
    }

    // Every hand lets go.
    void letGo() {
      while (!physical.empty()) {
        keyUp(physical.begin()->first);
      }
      while (!buttons.empty()) {
        const uint32_t button = *buttons.begin();
        buttons.erase(buttons.begin());
        apply(assist.button(button, false, now));
      }
    }

    void finish(bool byReset) {
      letGo();
      now += 100000;
      apply(assist.expired(now));
      const KeyAssistResult quiet = assist.expired(now + 100000);
      require(quiet.actions.empty() && !quiet.wake.has_value(), "a time that ran out did something with no key down");
      now += 100000;
      for (const uint32_t code : out) {
        require(roleOf(code) != KeyRole::Plain, "a plain key stayed down");
      }
      require(mouseButton == 0 || (settings.mouseKeys), "a button stayed down");
      if (byReset) {
        apply(assist.reset());
      } else {
        settings = {};
        settings.accessibilityShortcuts = false;
        configure();
      }
      require(out.empty(), "a key stayed down");
      require(mouseButton == 0, "the button stayed down");
      require(assist.idle(), "not idle at the end");
    }
  };

} // namespace

ANDROMEDA_TEST(noKeyStaysStuckWhateverHappens) {
  int taps = 0;
  for (uint32_t seed = 1; seed <= 4000; ++seed) {
    World world(seed);
    if (seed % 2 == 0) {
      world.settings.stickyKeys = true;
    }
    world.settings.slowKeys = seed % 5 == 0;
    world.settings.bounceKeys = seed % 3 == 0;
    world.settings.mouseKeys = seed % 7 < 3;
    world.configure();
    for (world.step = 0; world.step < 400 && world.failures == 0; ++world.step) {
      world.act();
    }
    world.finish(seed % 4 < 2);
    taps += world.taps;
    if (world.failures != 0) {
      break;
    }
  }
  CHECK(taps > 0);
}

int main() { return RUN_TESTS(); }
