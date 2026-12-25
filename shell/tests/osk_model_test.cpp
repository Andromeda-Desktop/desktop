#include "core/input/key_modifiers.h"
#include "shell/osk/osk_model.h"
#include "tests/test_check.h"

#include <cmath>
#include <linux/input-event-codes.h>
#include <string>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  using Clock = OskModel::Clock;
  using std::chrono::milliseconds;

  struct Rig {
    OskKeymap keymap;
    OskModel model{keymap};
    std::vector<OskKeyEvent> events;
    int hides = 0;
    Clock::time_point now{};

    explicit Rig(OskPlace place = OskPlace::Lock, OskDesign design = OskDesign::Deck, OskLook look = OskLook::Backlit) {
      keymap.load({}, {"np"});
      model.keymapChanged();
      model.setBoard(design, look, place);
      model.setHost({
          .key = [this](const OskKeyEvent& event) { events.push_back(event); },
          .hide = [this] { ++hides; },
          .changed = {},
      });
    }

    [[nodiscard]] const OskKey* find(std::uint32_t code, OskAction action, char32_t character) const {
      for (const OskKey& key : model.board().keys) {
        if (key.code == code && key.action == action && key.character == character) {
          return &key;
        }
      }
      return nullptr;
    }
    void down(const OskKey* key, OskModel::Contact contact = 1) {
      TEST_CHECK(key != nullptr);
      TEST_CHECK(model.press(contact, key->x + key->w * 0.5F, key->y + key->h * 0.5F, now));
    }
    void tap(std::uint32_t code) {
      down(find(code, OskAction::None, 0));
      model.release(1);
      now += milliseconds(100);
    }
    void tap(OskAction action) {
      down(find(0, action, 0));
      model.release(1);
      now += milliseconds(100);
    }
    void tapSymbol(char32_t character) {
      down(find(0, OskAction::None, character));
      model.release(1);
      now += milliseconds(100);
    }
    // The characters typed since the last call.
    std::u32string typed() {
      std::u32string out;
      for (const OskKeyEvent& event : events) {
        if (event.pressed && event.utf32 != 0) {
          out.push_back(static_cast<char32_t>(event.utf32));
        }
      }
      events.clear();
      return out;
    }
  };

  void checkBoard(const OskBoardInput& in) {
    const OskBoard board = oskBoard(in);
    TEST_CHECK(!board.keys.empty());
    for (std::size_t i = 0; i < board.keys.size(); ++i) {
      const OskKey& a = board.keys[i];
      TEST_CHECK(a.x >= 0.0F && a.y >= 0.0F && a.x + a.w <= board.w + 0.01F && a.y + a.h <= board.h + 0.01F);
      // Every key answers to its own middle, and no two overlap.
      TEST_CHECK(oskKeyAt(board, a.x + a.w * 0.5F, a.y + a.h * 0.5F) == static_cast<int>(i));
      for (std::size_t j = i + 1; j < board.keys.size(); ++j) {
        const OskKey& b = board.keys[j];
        const bool apart = a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y;
        TEST_CHECK(apart);
      }
    }
    // Keys that type are at least 48 tall and wide.
    for (const OskKey& key : board.keys) {
      if (key.kind == OskKeyKind::Letter) {
        TEST_CHECK(key.w >= 48.0F && key.h >= 48.0F);
      }
    }
    // Rows fill the keyboard: nothing but the case's own edge is out of reach.
    TEST_CHECK(oskKeyAt(board, -1.0F, 10.0F) == -1);
    TEST_CHECK(oskKeyAt(board, board.w * 0.5F, board.h + 1.0F) == -1);
  }

} // namespace

namespace {

  // The vowel signs of a held Nepali letter.
  void checkRing() {
    Rig rig(OskPlace::App);
    rig.tap(OskAction::Language);
    const auto ka = rig.keymap.find(1, 0x0915);
    TEST_CHECK(ka.has_value() && !ka->shift);
    const OskKey* key = rig.find(ka->code, OskAction::None, 0);
    rig.events.clear();
    rig.down(key);
    // Typed at once and whole, so the app does not repeat it.
    TEST_CHECK(rig.events.size() == 2 && rig.events[0].pressed && !rig.events[1].pressed);
    TEST_CHECK(rig.events[0].utf32 == 0x0915);
    rig.model.tick(rig.now + milliseconds(100));
    TEST_CHECK(!rig.model.ring().has_value() && rig.model.repeatAt().has_value());
    rig.model.tick(rig.now + milliseconds(500));
    TEST_CHECK(rig.model.ring().has_value() && !rig.model.repeatAt().has_value());
    const OskModel::Ring ring = *rig.model.ring();
    TEST_CHECK(ring.signs.size() >= 11 && ring.signs[0].symbol.utf32 == 0x093E && ring.picked == -1);
    TEST_CHECK(ring.x >= OskModel::Ring::kRadius && ring.y >= OskModel::Ring::kRadius);
    // Straight up is the first sign; the middle is none.
    rig.model.motion(1, ring.x, ring.y - OskModel::Ring::kSignRadius);
    TEST_CHECK(rig.model.ring()->picked == 0);
    rig.model.motion(1, ring.x + 4.0F, ring.y);
    TEST_CHECK(rig.model.ring()->picked == -1);
    for (std::size_t i = 0; i < ring.signs.size(); ++i) {
      const float angle = 6.2831853F * static_cast<float>(i) / static_cast<float>(ring.signs.size()) - 1.5707963F;
      rig.model.motion(1, ring.x + std::cos(angle) * 84.0F, ring.y + std::sin(angle) * 84.0F);
      TEST_CHECK(rig.model.ring()->picked == static_cast<int>(i));
    }
    rig.model.motion(1, ring.x, ring.y - OskModel::Ring::kSignRadius);
    rig.model.release(1);
    TEST_CHECK(!rig.model.ring().has_value() && rig.events.size() == 4);
    TEST_CHECK(rig.events[2].pressed && rig.events[2].utf32 == 0x093E && !rig.events[3].pressed);
    TEST_CHECK(rig.events[2].code == ring.signs[0].key.code);

    // Lifted in the middle, only the letter stays.
    rig.events.clear();
    rig.now += milliseconds(1000);
    rig.down(key);
    rig.model.tick(rig.now + milliseconds(500));
    rig.model.release(1);
    TEST_CHECK(rig.events.size() == 2);

    // No ring while a password is typed, nor on the lock screen: the key is held as a real one.
    rig.events.clear();
    rig.model.setPrivate(true);
    rig.down(key);
    rig.model.tick(rig.now + milliseconds(500));
    TEST_CHECK(!rig.model.ring().has_value() && rig.events.size() == 1);
    rig.model.release(1);
    Rig lock(OskPlace::Lock);
    lock.tap(OskAction::Language);
    lock.down(lock.find(ka->code, OskAction::None, 0));
    lock.model.tick(lock.now + milliseconds(500));
    TEST_CHECK(!lock.model.ring().has_value());

    // An English letter repeats in the app, as on a real keyboard.
    Rig english(OskPlace::App);
    english.down(english.find(KEY_K, OskAction::None, 0));
    TEST_CHECK(english.events.size() == 1 && !english.model.repeatAt().has_value());
  }

  // Ctrl with a Nepali letter is the shortcut on that key in English.
  void checkNepaliShortcut() {
    Rig rig(OskPlace::App);
    rig.tap(OskAction::Language);
    TEST_CHECK(!rig.model.names());
    rig.tap(OskAction::Ctrl);
    TEST_CHECK(rig.model.names() && rig.model.symbol(*rig.find(KEY_C, OskAction::None, 0)).utf32 == 'c');
    rig.events.clear();
    rig.tap(KEY_C);
    TEST_CHECK(rig.events.size() == 2 && rig.events[0].layout == 0 && rig.events[0].code == KEY_C);
    TEST_CHECK(rig.events[0].modifiers == KeyMod::Ctrl && !rig.model.names());
    rig.events.clear();
    rig.tap(KEY_C);
    TEST_CHECK(rig.events[0].layout == 1 && rig.events[0].utf32 == 0x091B - 1);
  }

} // namespace

int main() {
  checkRing();
  checkNepaliShortcut();
  for (const OskDesign design : {OskDesign::Deck, OskDesign::Pocket}) {
    for (const OskLook look : {OskLook::Backlit, OskLook::Clear}) {
      for (const OskPlace place : {OskPlace::App, OskPlace::Lock, OskPlace::Login}) {
        for (const bool languages : {false, true}) {
          for (const bool symbols : {false, true}) {
            checkBoard({design, look, place, symbols, languages, languages});
          }
        }
      }
    }
  }
  {
    // Deck fits a 1280 wide screen.
    const OskBoard lock = oskBoard({.place = OskPlace::Lock});
    TEST_CHECK(std::abs(lock.w - 980.0F) <= 4.0F && std::abs(lock.h - 280.0F) <= 0.01F);
    TEST_CHECK(std::abs(oskBoard({.place = OskPlace::App}).h - 320.0F) <= 0.01F);
  }
  {
    // Plain letters, one capital, digits and what Shift makes of them.
    Rig rig;
    rig.tap(KEY_A);
    rig.tap(OskAction::Shift);
    rig.tap(KEY_A);
    rig.tap(KEY_A);
    rig.tap(KEY_2);
    rig.tap(OskAction::Shift);
    rig.tap(KEY_2);
    rig.tap(KEY_SPACE);
    TEST_CHECK(rig.typed() == U"aAa2@ ");
    // Caps Lock turns letters, not digits; Shift turns them back.
    rig.tap(OskAction::Caps);
    rig.tap(KEY_B);
    rig.tap(KEY_1);
    rig.tap(OskAction::Shift);
    rig.tap(KEY_B);
    rig.tap(OskAction::Caps);
    rig.tap(KEY_B);
    TEST_CHECK(rig.typed() == U"B1bb");
    // Two quick taps on Shift are Caps Lock.
    rig.tap(OskAction::Shift);
    rig.tap(OskAction::Shift);
    TEST_CHECK(rig.model.caps() && rig.model.shift() == OskModel::Latch::Off);
    rig.tap(OskAction::Caps);
    // Two slow ones cancel out.
    rig.tap(OskAction::Shift);
    rig.now += milliseconds(900);
    rig.tap(OskAction::Shift);
    TEST_CHECK(!rig.model.caps() && rig.model.shift() == OskModel::Latch::Off);
  }
  {
    // Two thumbs: the second key goes down before the first lifts, and both type.
    Rig rig;
    rig.down(rig.find(KEY_H, OskAction::None, 0), 1);
    rig.down(rig.find(KEY_I, OskAction::None, 0), 2);
    rig.model.release(1);
    rig.model.release(2);
    TEST_CHECK(rig.events.size() == 4);
    TEST_CHECK(rig.events[2].code == KEY_H && !rig.events[2].pressed);
    TEST_CHECK(rig.typed() == U"hi");
    // Shift held under one finger covers every key until it lifts.
    rig.down(rig.find(0, OskAction::Shift, 0), 1);
    rig.down(rig.find(KEY_H, OskAction::None, 0), 2);
    rig.model.release(2);
    rig.down(rig.find(KEY_I, OskAction::None, 0), 2);
    rig.model.release(2);
    rig.model.release(1);
    rig.tap(KEY_J);
    TEST_CHECK(rig.typed() == U"HIj");
  }
  {
    // Enter and Backspace are the keys a real keyboard sends.
    Rig rig;
    rig.tap(KEY_ENTER);
    TEST_CHECK(rig.events.front().sym == XKB_KEY_Return);
    rig.events.clear();
    // Backspace repeats while held, and stops when the finger lifts.
    rig.down(rig.find(KEY_BACKSPACE, OskAction::None, 0));
    TEST_CHECK(rig.events.size() == 1 && rig.events[0].sym == XKB_KEY_BackSpace);
    TEST_CHECK(rig.model.repeatAt().has_value());
    rig.model.tick(rig.now + milliseconds(100));
    TEST_CHECK(rig.events.size() == 1);
    rig.model.tick(rig.now + milliseconds(500));
    rig.model.tick(rig.now + milliseconds(550));
    TEST_CHECK(rig.events.size() == 3 && rig.events[2].repeat);
    rig.model.release(1);
    TEST_CHECK(!rig.model.repeatAt().has_value());
    rig.events.clear();
    // A letter of a password never repeats.
    rig.down(rig.find(KEY_A, OskAction::None, 0));
    TEST_CHECK(!rig.model.repeatAt().has_value());
    rig.model.release(1);
  }
  {
    // Nepali types what the computer's own Nepali layout types; Pocket gains the key right of L.
    Rig rig(OskPlace::Lock, OskDesign::Pocket);
    TEST_CHECK(rig.keymap.count() == 2 && rig.keymap.name(0) == "English" && rig.keymap.name(1) == "नेपाली");
    TEST_CHECK(rig.find(KEY_SLASH, OskAction::None, 0) == nullptr);
    rig.tap(OskAction::Language);
    TEST_CHECK(rig.model.layout() == 1);
    TEST_CHECK(rig.find(KEY_SLASH, OskAction::None, 0) != nullptr);
    rig.tap(KEY_K);
    rig.tap(KEY_A);
    rig.tap(OskAction::Shift);
    rig.tap(KEY_K);
    TEST_CHECK(rig.typed() == U"\u0915\u093E\u0916");
    // A vowel sign is its own legend: the font puts it on a dotted circle.
    TEST_CHECK(OskKeymap::legend(rig.keymap.symbol(1, KEY_A, false)) == "\u093E");
    // The screen locks again: English, letters, no latch.
    rig.tap(OskAction::Shift);
    rig.model.keymapChanged();
    TEST_CHECK(rig.model.layout() == 0 && rig.model.shift() == OskModel::Latch::Off);
  }
  {
    // The page of symbols, as characters and as the English keys that type them.
    Rig rig(OskPlace::App, OskDesign::Pocket);
    rig.tap(OskAction::Symbols);
    rig.tapSymbol(U'@');
    rig.tapSymbol(U'7');
    TEST_CHECK(rig.events[0].code == KEY_2 && rig.events[0].modifiers == KeyMod::Shift);
    TEST_CHECK(rig.events[2].code == KEY_7 && rig.events[2].modifiers == 0);
    TEST_CHECK(rig.typed() == U"@7");
  }
  {
    // A shortcut: Ctrl latches for one key, and the key carries it down and up.
    Rig rig(OskPlace::App);
    rig.tap(OskAction::Ctrl);
    rig.tap(KEY_C);
    rig.tap(KEY_C);
    TEST_CHECK(rig.events.size() == 4);
    TEST_CHECK(rig.events[0].code == KEY_C && rig.events[0].modifiers == KeyMod::Ctrl);
    TEST_CHECK(rig.events[1].modifiers == KeyMod::Ctrl && !rig.events[1].pressed);
    TEST_CHECK(rig.events[2].modifiers == 0);
    rig.events.clear();
    // Super twice is the Super key alone.
    rig.tap(OskAction::Super);
    rig.tap(OskAction::Super);
    TEST_CHECK(rig.events.size() == 2 && rig.events[0].code == KEY_LEFTMETA && !rig.events[1].pressed);
    rig.events.clear();
    // Hiding with a key down lifts it: no key sticks in an app.
    rig.down(rig.find(KEY_X, OskAction::None, 0));
    rig.model.reset();
    TEST_CHECK(rig.events.size() == 2 && !rig.events[1].pressed && rig.events[1].code == KEY_X);
    TEST_CHECK(!rig.model.holds(1));
  }
  {
    // Hide acts when the finger lifts, once.
    Rig rig;
    rig.down(rig.find(0, OskAction::Hide, 0));
    TEST_CHECK(rig.hides == 0);
    rig.model.release(1);
    TEST_CHECK(rig.hides == 1);
    rig.down(rig.find(0, OskAction::Hide, 0));
    rig.model.reset();
    TEST_CHECK(rig.hides == 1);
  }
  {
    // A dead key waits for its letter on the lock screen, and shows its accent.
    Rig rig;
    rig.keymap.load({}, {"fr"});
    rig.model.keymapChanged();
    rig.tap(OskAction::Language);
    TEST_CHECK(OskKeymap::legend(rig.keymap.symbol(1, KEY_LEFTBRACE, false)) == "^");
  }
  {
    // No keyboard plugged in, or a keymap that does not parse: English still works.
    OskKeymap keymap;
    keymap.load("this is not a keymap");
    TEST_CHECK(keymap.count() == 1 && keymap.symbol(0, KEY_A, false).utf32 == U'a');
    TEST_CHECK(!keymap.text(0).empty());
  }
  return 0;
}
