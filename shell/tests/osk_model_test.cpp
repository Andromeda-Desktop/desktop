#include "core/input/key_modifiers.h"
#include "shell/osk/osk_model.h"
#include "tests/test_check.h"

#include <cmath>
#include <linux/input-event-codes.h>
#include <string>
#include <utility>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  using Clock = OskModel::Clock;
  using std::chrono::milliseconds;

  struct Rig {
    OskKeymap keymap;
    OskModel model{keymap};
    std::vector<OskKeyEvent> events;
    // What went as text: accents and signs no key types.
    std::vector<std::string> texts;
    int hides = 0;
    Clock::time_point now{};

    explicit Rig(OskPlace place = OskPlace::Lock, OskDesign design = OskDesign::Deck, OskLook look = OskLook::Backlit) {
      keymap.load({}, {"np"});
      model.keymapChanged();
      model.setBoard(design, look, place);
      model.setHost({
          .key = [this](const OskKeyEvent& event) { events.push_back(event); },
          .text = [this](std::string_view text) { texts.emplace_back(text); },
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

    // An English letter without accents goes down with the finger and repeats in the app, as on a real keyboard.
    Rig english(OskPlace::App);
    english.down(english.find(KEY_Q, OskAction::None, 0));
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

  // What a held letter offers, read from the ring it opens; empty: it typed on press.
  std::u32string held(Rig& rig, std::uint32_t code) {
    rig.down(rig.find(code, OskAction::None, 0));
    rig.model.tick(rig.now + milliseconds(500));
    std::u32string out;
    if (const auto& ring = rig.model.ring()) {
      for (const auto& sign : ring->signs) {
        out.push_back(static_cast<char32_t>(sign.symbol.utf32));
      }
    }
    rig.model.cancel(1);
    rig.events.clear();
    rig.texts.clear();
    return out;
  }

  // The finger of the ring goes to its sign number `index`, `radius` from the middle.
  void slide(Rig& rig, int index, float radius = OskModel::Ring::kSignRadius) {
    const OskModel::Ring& ring = *rig.model.ring();
    const float angle = 6.2831853F * static_cast<float>(index) / static_cast<float>(ring.signs.size()) - 1.5707963F;
    rig.model.motion(1, ring.x + std::cos(angle) * radius, ring.y + std::sin(angle) * radius);
  }

  // The accents of a held Latin letter, which waits for its finger.
  void checkAccents() {
    Rig rig(OskPlace::App);
    const OskKey* e = rig.find(KEY_E, OskAction::None, 0);
    rig.down(e);
    TEST_CHECK(rig.events.empty() && rig.model.repeatAt().has_value());
    rig.model.tick(rig.now + milliseconds(500));
    TEST_CHECK(rig.model.ring().has_value() && rig.model.ring()->kind == OskModel::Ring::Kind::Accents);
    TEST_CHECK(rig.model.ring()->signs.size() == 8 && rig.model.ring()->picked == -1);
    slide(rig, 1);
    TEST_CHECK(rig.model.ring()->picked == 1);
    rig.model.release(1);
    // The accent alone: the plain letter never went out.
    TEST_CHECK(rig.events.empty() && rig.texts == std::vector<std::string>{"é"});
    rig.texts.clear();

    // A tap types on lift, down and up.
    rig.down(e);
    TEST_CHECK(rig.events.empty());
    rig.model.release(1);
    TEST_CHECK(rig.events.size() == 2 && rig.events[0].pressed && !rig.events[1].pressed);
    TEST_CHECK(rig.typed() == U"e" && rig.texts.empty());

    // In the hub, and off the ring, the letter stays plain.
    for (const float radius : {10.0F, OskModel::Ring::kRadius + 20.0F}) {
      rig.down(e);
      rig.model.tick(rig.now + milliseconds(500));
      slide(rig, 1);
      slide(rig, 1, radius);
      TEST_CHECK(rig.model.ring()->picked == -1);
      rig.model.release(1);
      TEST_CHECK(rig.typed() == U"e" && rig.texts.empty());
    }

    // One accent does not own the whole circle.
    rig.down(rig.find(KEY_J, OskAction::None, 0));
    rig.model.tick(rig.now + milliseconds(500));
    slide(rig, 0);
    TEST_CHECK(rig.model.ring()->picked == 0);
    const OskModel::Ring one = *rig.model.ring();
    rig.model.motion(1, one.x, one.y + OskModel::Ring::kSignRadius);
    TEST_CHECK(rig.model.ring()->picked == -1);
    rig.model.release(1);
    TEST_CHECK(rig.typed() == U"j");

    // Another finger lands: what waits goes first, so the order of typing stays.
    rig.down(e, 1);
    rig.down(rig.find(KEY_Q, OskAction::None, 0), 2);
    TEST_CHECK(rig.events.size() == 3 && rig.events[0].code == KEY_E && rig.events[2].code == KEY_Q);
    rig.model.release(1);
    rig.model.release(2);
    TEST_CHECK(rig.typed() == U"eq" && rig.events.empty());
    // With the ring open and an accent picked, that accent goes first.
    rig.down(e, 1);
    rig.model.tick(rig.now + milliseconds(500));
    slide(rig, 0);
    rig.down(rig.find(KEY_Q, OskAction::None, 0), 2);
    TEST_CHECK(rig.texts == std::vector<std::string>{"è"} && !rig.model.ring().has_value());
    rig.model.release(1);
    rig.model.release(2);
    TEST_CHECK(rig.typed() == U"q" && rig.texts.size() == 1);
    rig.texts.clear();

    // Capitals with Shift and with Caps Lock.
    rig.tap(OskAction::Shift);
    TEST_CHECK(held(rig, KEY_E).starts_with(U"ÈÉ"));
    rig.tap(OskAction::Caps);
    TEST_CHECK(held(rig, KEY_E).starts_with(U"ÈÉ"));
    TEST_CHECK(held(rig, KEY_S).starts_with(U"\u1E9E"));
    rig.tap(OskAction::Caps);
  }

  // A pending letter never types after the keyboard was told to stop.
  void checkPendingDropped() {
    const auto pending = [](auto&& stop) {
      Rig rig(OskPlace::App);
      rig.down(rig.find(KEY_E, OskAction::None, 0));
      stop(rig.model);
      rig.model.tick(rig.now + milliseconds(500));
      TEST_CHECK(!rig.model.ring().has_value());
      rig.model.release(1);
      TEST_CHECK(rig.typed().empty() && rig.texts.empty());
    };
    pending([](OskModel& model) { model.cancel(1); });
    pending([](OskModel& model) { model.reset(); });
    pending([](OskModel& model) { model.setPrivate(true); });
    pending([](OskModel& model) { model.keymapChanged(); });
    pending([](OskModel& model) { model.setField(OskPage::Number); });
    pending([](OskModel& model) { model.setBoard(OskDesign::Pocket, OskLook::Clear, OskPlace::App); });
    // A ring already open is dropped with it.
    Rig rig(OskPlace::App);
    rig.down(rig.find(KEY_E, OskAction::None, 0));
    rig.model.tick(rig.now + milliseconds(500));
    slide(rig, 1);
    rig.model.cancel(1);
    TEST_CHECK(!rig.model.ring().has_value() && rig.typed().empty() && rig.texts.empty());
  }

  void checkNoRing() {
    // With Ctrl on, in a password field and on the lock screen the letter types on press.
    Rig ctrl(OskPlace::App);
    ctrl.tap(OskAction::Ctrl);
    ctrl.down(ctrl.find(KEY_E, OskAction::None, 0));
    TEST_CHECK(ctrl.events.size() == 1 && !ctrl.model.repeatAt().has_value());
    Rig secret(OskPlace::App);
    secret.model.setPrivate(true);
    secret.down(secret.find(KEY_E, OskAction::None, 0));
    TEST_CHECK(secret.events.size() == 1 && !secret.model.repeatAt().has_value());
    Rig lock;
    lock.down(lock.find(KEY_E, OskAction::None, 0));
    TEST_CHECK(lock.events.size() == 1 && !lock.model.repeatAt().has_value());
  }

  void checkAccentsOfLayouts() {
    Rig rig(OskPlace::App);
    rig.keymap.load({}, {"de"});
    rig.model.keymapChanged();
    // The user's layouts lead: German brings ä, ö, ü and ß in front.
    TEST_CHECK(held(rig, KEY_U).starts_with(U"ü") && held(rig, KEY_S).starts_with(U"ß"));
    // On the German layout they have keys of their own, and their place in the ring goes to another.
    rig.tap(OskAction::Language);
    TEST_CHECK(held(rig, KEY_U).find(U'ü') == std::u32string::npos);
    TEST_CHECK(held(rig, KEY_O).find(U'ö') == std::u32string::npos);
    // Pocket's letters have no key for them.
    rig.model.setBoard(OskDesign::Pocket, OskLook::Backlit, OskPlace::App);
    TEST_CHECK(held(rig, KEY_U).starts_with(U"ü"));

    // The interface language leads too.
    Rig polish(OskPlace::App);
    TEST_CHECK(held(polish, KEY_Z).starts_with(U"žźż"));
    polish.model.setLanguage("pl");
    TEST_CHECK(held(polish, KEY_Z).starts_with(U"źż"));

    // A ring kept on the board lies under a finger at its edge: only a finger that slid picks.
    Rig edge(OskPlace::App, OskDesign::Pocket);
    const OskKey* e = edge.find(KEY_E, OskAction::None, 0);
    edge.down(e);
    edge.model.tick(edge.now + milliseconds(500));
    edge.model.motion(1, e->x + e->w * 0.5F + 2.0F, e->y + e->h * 0.5F);
    TEST_CHECK(edge.model.ring()->picked == -1);
    edge.model.release(1);
    TEST_CHECK(edge.typed() == U"e" && edge.texts.empty());
  }

  // The pads of number, phone and PIN fields.
  void checkPads() {
    TEST_CHECK(oskPageFor(2) == OskPage::Number && oskPageFor(3) == OskPage::Number);
    TEST_CHECK(oskPageFor(4) == OskPage::Phone && oskPageFor(9) == OskPage::Pin);
    TEST_CHECK(oskPageFor(0) == OskPage::Letters && oskPageFor(8) == OskPage::Letters);

    Rig rig(OskPlace::App);
    rig.model.setDecimal(U',');
    rig.tap(OskAction::Ctrl);
    rig.model.setField(OskPage::Number);
    TEST_CHECK(rig.model.page() == OskPage::Number && rig.model.board().keys.size() == 16);
    TEST_CHECK(rig.find(KEY_E, OskAction::None, 0) == nullptr);
    rig.events.clear();
    rig.tapSymbol(U'4');
    // The latch of the letters page does not follow onto a pad.
    TEST_CHECK(rig.events.size() == 2 && rig.events[0].code == KEY_4 && rig.events[0].modifiers == 0);
    rig.events.clear();
    rig.tapSymbol(U',');
    rig.tapSymbol(U'-');
    TEST_CHECK(rig.events[0].code == KEY_COMMA && rig.typed() == U",-");

    // ABC stays on the letters while the field is the same, and a new field brings its pad again.
    rig.tap(OskAction::Symbols);
    TEST_CHECK(rig.model.page() == OskPage::Letters);
    rig.model.setField(OskPage::Number);
    TEST_CHECK(rig.model.page() == OskPage::Letters);
    rig.model.setField(std::nullopt);
    rig.model.setField(OskPage::Number);
    TEST_CHECK(rig.model.page() == OskPage::Number);
    // Hidden and shown again it has the field's page, and the letters once no field has the caret.
    rig.model.reset();
    TEST_CHECK(rig.model.page() == OskPage::Number);
    rig.model.setField(std::nullopt);
    rig.model.showFieldPage();
    TEST_CHECK(rig.model.page() == OskPage::Letters);

    rig.model.setField(OskPage::Phone);
    TEST_CHECK(rig.find(0, OskAction::None, U'+') != nullptr && rig.find(0, OskAction::None, U'#') != nullptr);
    TEST_CHECK(rig.find(0, OskAction::None, U'-') == nullptr && rig.find(0, OskAction::None, U',') == nullptr);
    rig.model.setField(OskPage::Pin);
    TEST_CHECK(rig.model.board().keys.size() == 14);
    TEST_CHECK(rig.find(0, OskAction::None, U'-') == nullptr && rig.find(0, OskAction::None, U',') == nullptr);
    // The row's other keys share the space.
    TEST_CHECK(rig.find(0, OskAction::None, U'4')->w > rig.find(0, OskAction::None, U'1')->w);

    // Pocket Backlit has its x in the head: the hide key's place types.
    Rig pocket(OskPlace::App, OskDesign::Pocket);
    pocket.model.setField(OskPage::Phone);
    TEST_CHECK(pocket.find(0, OskAction::None, U'*') != nullptr);
    pocket.model.setField(OskPage::Number);
    TEST_CHECK(pocket.find(KEY_TAB, OskAction::None, 0) != nullptr && pocket.find(0, OskAction::None, U'*') == nullptr);
    Rig clear(OskPlace::App, OskDesign::Pocket, OskLook::Clear);
    clear.model.setField(OskPage::Phone);
    TEST_CHECK(clear.find(0, OskAction::Hide, 0) != nullptr && clear.find(0, OskAction::None, U'*') == nullptr);

    // A digit is the layout's own key where that has it unshifted, else the English one.
    for (const auto& [layout, own] : {std::pair{"de", true}, std::pair{"fr", false}, std::pair{"np", false}}) {
      Rig other(OskPlace::App);
      other.keymap.load({}, {layout});
      other.model.keymapChanged();
      other.tap(OskAction::Language);
      other.model.setField(OskPage::Number);
      other.tapSymbol(U'1');
      TEST_CHECK(other.events[0].code == KEY_1 && other.events[0].modifiers == 0);
      TEST_CHECK(other.events[0].layout == (own ? 1U : 0U) && other.typed() == U"1");
    }

    // A decimal sign no key types goes as text.
    Rig persian(OskPlace::App);
    persian.model.setDecimal(U'\u066B');
    persian.model.setField(OskPage::Number);
    persian.tapSymbol(U'\u066B');
    TEST_CHECK(persian.events.empty() && persian.texts == std::vector<std::string>{"\u066B"});

    // The lock and login screens have letters only.
    Rig lock;
    lock.model.setField(OskPage::Number);
    TEST_CHECK(lock.find(KEY_E, OskAction::None, 0) != nullptr);
  }

} // namespace

int main() {
  checkRing();
  checkNepaliShortcut();
  checkAccents();
  checkPendingDropped();
  checkNoRing();
  checkAccentsOfLayouts();
  checkPads();
  {
    // Every page has the same height in its design and never more than the letters' width.
    for (const OskDesign design : {OskDesign::Deck, OskDesign::Pocket}) {
      for (const OskLook look : {OskLook::Backlit, OskLook::Clear}) {
        const OskBoard letters = oskBoard({.design = design, .look = look});
        for (const OskPage page : {OskPage::Number, OskPage::Phone, OskPage::Pin}) {
          const OskBoard pad = oskBoard({.design = design, .look = look, .page = page});
          TEST_CHECK(pad.h == letters.h && pad.room == letters.w && pad.w < letters.w);
        }
      }
    }
    TEST_CHECK(oskBoard({.page = OskPage::Number}).w == 516.0F);
    TEST_CHECK(oskBoard({.design = OskDesign::Pocket, .page = OskPage::Number}).w == 356.0F);
    TEST_CHECK(oskBoard({.design = OskDesign::Pocket, .look = OskLook::Clear, .page = OskPage::Pin}).w == 364.0F);
  }
  for (const OskDesign design : {OskDesign::Deck, OskDesign::Pocket}) {
    for (const OskLook look : {OskLook::Backlit, OskLook::Clear}) {
      for (const OskPlace place : {OskPlace::App, OskPlace::Lock, OskPlace::Login}) {
        for (const bool languages : {false, true}) {
          for (const OskPage page :
               {OskPage::Letters, OskPage::Symbols, OskPage::Number, OskPage::Phone, OskPage::Pin}) {
            checkBoard({design, look, place, page, languages, languages});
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
