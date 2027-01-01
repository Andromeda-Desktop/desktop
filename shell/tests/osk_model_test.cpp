#include "core/input/key_modifiers.h"
#include "shell/osk/osk_model.h"
#include "shell/osk/osk_spot.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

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

    explicit Rig(OskPlace place = OskPlace::Lock, OskDesign design = OskDesign::Deck, OskLook look = OskLook::Soft) {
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
    pending([](OskModel& model) { model.setBoard(OskDesign::Pocket, OskLook::Dots, OskPlace::App); });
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
    rig.model.setBoard(OskDesign::Pocket, OskLook::Soft, OskPlace::App);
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

  // Fn: the function keys and the ones that have no place of their own.
  void checkFunction() {
    for (const OskLook look : {OskLook::Soft, OskLook::Dots}) {
      Rig rig(OskPlace::App, OskDesign::Deck, look);
      const std::vector<OskKey> before = rig.model.board().keys;
      rig.tap(OskAction::Function);
      // Every key keeps its place.
      TEST_CHECK(rig.model.board().keys.size() == before.size());
      for (std::size_t i = 0; i < before.size(); ++i) {
        const OskKey& after = rig.model.board().keys[i];
        TEST_CHECK(after.x == before[i].x && after.y == before[i].y && after.w == before[i].w);
        TEST_CHECK(after.action == before[i].action);
      }
      rig.tap(KEY_F5);
      TEST_CHECK(rig.events.size() == 2 && rig.events[0].code == KEY_F5 && rig.events[0].modifiers == 0);
      TEST_CHECK(rig.events[1].code == KEY_F5 && !rig.events[1].pressed);
      // For one key; two quick taps keep it.
      TEST_CHECK(rig.find(KEY_F5, OskAction::None, 0) == nullptr && rig.find(KEY_5, OskAction::None, 0) != nullptr);
      rig.tap(OskAction::Function);
      rig.tap(OskAction::Function);
      for (const std::uint32_t code :
           {KEY_F1, KEY_F10, KEY_F11, KEY_F12, KEY_GRAVE, KEY_DELETE, KEY_HOME, KEY_END, KEY_UP, KEY_DOWN}) {
        rig.events.clear();
        rig.tap(code);
        TEST_CHECK(rig.events.size() == 2 && rig.events[0].code == code);
      }
      rig.tap(OskAction::Function);
      TEST_CHECK(rig.find(KEY_ESC, OskAction::None, 0) != nullptr);
      // With another latch: Alt F4, and the tilde.
      rig.tap(OskAction::Alt);
      rig.tap(OskAction::Function);
      rig.events.clear();
      rig.tap(KEY_F4);
      TEST_CHECK(rig.events[0].code == KEY_F4 && rig.events[0].modifiers == KeyMod::Alt);
      rig.tap(OskAction::Shift);
      rig.tap(OskAction::Function);
      rig.events.clear();
      rig.tap(KEY_GRAVE);
      TEST_CHECK(rig.typed() == U"~");
      // Held under one finger it covers every key until it lifts.
      rig.down(rig.find(0, OskAction::Function, 0), 1);
      for (const std::uint32_t code : {KEY_F1, KEY_F2}) {
        rig.down(rig.find(code, OskAction::None, 0), 2);
        rig.model.release(2);
      }
      rig.model.release(1);
      TEST_CHECK(rig.find(KEY_F1, OskAction::None, 0) == nullptr);
      // A pad has no Fn, and hiding clears it.
      rig.tap(OskAction::Function);
      rig.model.setField(OskPage::Number);
      rig.tap(OskAction::Symbols);
      TEST_CHECK(rig.find(KEY_1, OskAction::None, 0) != nullptr);
      rig.tap(OskAction::Function);
      rig.model.reset();
      TEST_CHECK(rig.find(KEY_1, OskAction::None, 0) != nullptr);
    }
    // While a password is typed Home, End and Del are there too, and the digits stay.
    for (const OskLook look : {OskLook::Soft, OskLook::Dots}) {
      Rig lock(OskPlace::Lock, OskDesign::Deck, look);
      TEST_CHECK(lock.find(KEY_GRAVE, OskAction::None, 0) != nullptr);
      lock.tap(OskAction::Function);
      for (const std::uint32_t code : {KEY_HOME, KEY_END, KEY_DELETE, KEY_1, KEY_GRAVE}) {
        TEST_CHECK(lock.find(code, OskAction::None, 0) != nullptr);
      }
    }
    // Pocket has the keys around the letters on its symbols page.
    Rig pocket(OskPlace::App, OskDesign::Pocket);
    pocket.tap(OskAction::Symbols);
    for (const std::uint32_t code : {KEY_ESC, KEY_TAB, KEY_LEFT, KEY_UP, KEY_DOWN, KEY_RIGHT}) {
      TEST_CHECK(pocket.find(code, OskAction::None, 0) != nullptr);
    }
    pocket.tap(OskAction::Ctrl);
    pocket.tap(OskAction::Symbols);
    pocket.events.clear();
    pocket.tap(KEY_C);
    TEST_CHECK(pocket.events[0].code == KEY_C && pocket.events[0].modifiers == KeyMod::Ctrl);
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
    // The handle is a key of its own.
    TEST_CHECK(rig.model.page() == OskPage::Number && rig.model.board().keys.size() == 17);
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
    TEST_CHECK(rig.model.board().keys.size() == 15);
    TEST_CHECK(rig.find(0, OskAction::None, U'-') == nullptr && rig.find(0, OskAction::None, U',') == nullptr);
    // The digits keep their columns, and Enter fills its row.
    TEST_CHECK(rig.find(0, OskAction::None, U'4')->x == rig.find(0, OskAction::None, U'1')->x);
    TEST_CHECK(rig.find(0, OskAction::None, U'0')->x == rig.find(0, OskAction::None, U'8')->x);

    // Pocket has its x beside the handle: the hide key's place types.
    Rig pocket(OskPlace::App, OskDesign::Pocket);
    pocket.model.setField(OskPage::Phone);
    TEST_CHECK(pocket.find(0, OskAction::None, U'*') != nullptr);
    pocket.model.setField(OskPage::Number);
    TEST_CHECK(pocket.find(KEY_TAB, OskAction::None, 0) != nullptr && pocket.find(0, OskAction::None, U'*') == nullptr);
    TEST_CHECK(pocket.find(0, OskAction::Hide, 0) != nullptr);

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

namespace {

  // Where Deck stands: a share of the way it can go.
  void checkSpot() {
    const OskField wide{.left = 8, .top = 38, .right = 2232, .bottom = 1392, .caseW = 1118, .caseH = 340};
    // The bottom, in the middle.
    TEST_CHECK((wide.cornerAt({}) == OskField::Corner{8 + (2224 - 1118) / 2, 1392 - 340}));
    // Dragged to a corner it is in that corner of a smaller screen too.
    const OskField small{.left = 8, .top = 38, .right = 1272, .bottom = 792, .caseW = 1016, .caseH = 308};
    TEST_CHECK((small.cornerAt(wide.spotAt({8, 38})) == OskField::Corner{8, 38}));
    TEST_CHECK((small.cornerAt(wide.spotAt({1114, 38})) == OskField::Corner{256, 38}));
    // Any place comes back to within a pixel.
    const OskField::Corner at = wide.cornerAt(wide.spotAt({411, 777}));
    TEST_CHECK(std::abs(at.x - 411) <= 1 && std::abs(at.y - 777) <= 1);
    // Close to an edge or the middle it goes there, and never past an edge.
    TEST_CHECK((wide.pulled({30, 60}, 28) == OskField::Corner{8, 38}));
    TEST_CHECK((wide.pulled({570, 700}, 28) == OskField::Corner{561, 700}));
    TEST_CHECK((wide.pulled({400, 700}, 28) == OskField::Corner{400, 700}));
    TEST_CHECK((wide.pulled({5000, 5000}, 28) == OskField::Corner{1114, 1052}));
    // No way to go sideways: the share is kept for a wider screen.
    const OskField tight{.left = 8, .top = 38, .right = 1024, .bottom = 792, .caseW = 1016, .caseH = 308};
    TEST_CHECK((tight.spotAt({8, 38}, {0.25F, 1.0F}) == OskSpot{0.25F, 0.0F}));

    TEST_CHECK(oskSpotFrom(oskSpotText({0.25F, 1.0F})) == std::optional(OskSpot{0.25F, 1.0F}));
    for (const char* text : {"", "0.5", "0.5 ", "a b", "0.5 1.5", "-1 0", "0.5 1 2", "nan 0"}) {
      TEST_CHECK(!oskSpotFrom(text).has_value());
    }
  }

} // namespace

TEST_MAIN(osk_model) {
  checkSpot();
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
      for (const OskLook look : {OskLook::Soft, OskLook::Dots}) {
        const OskBoard letters = oskBoard({.design = design, .look = look});
        for (const OskPage page : {OskPage::Number, OskPage::Phone, OskPage::Pin}) {
          const OskBoard pad = oskBoard({.design = design, .look = look, .page = page});
          TEST_CHECK(pad.h == letters.h && pad.w < letters.w);
          TEST_CHECK(pad.roomW == letters.w && pad.roomH == letters.roomH);
        }
        // Pocket's symbols are the one page that is taller, and its surface has the room for it.
        const OskBoard symbols = oskBoard({.design = design, .look = look, .page = OskPage::Symbols});
        TEST_CHECK(symbols.w == letters.w && symbols.h == letters.roomH);
        TEST_CHECK((symbols.h > letters.h) == (design == OskDesign::Pocket));
      }
    }
    TEST_CHECK(oskBoard({.page = OskPage::Number}).w == 522.0F);
    TEST_CHECK(oskBoard({.design = OskDesign::Pocket, .page = OskPage::Number}).w == 358.0F);
  }
  for (const OskDesign design : {OskDesign::Deck, OskDesign::Pocket}) {
    for (const OskLook look : {OskLook::Soft, OskLook::Dots}) {
      for (const OskPlace place : {OskPlace::App, OskPlace::Lock, OskPlace::Login}) {
        for (const bool languages : {false, true}) {
          for (const OskPage page :
               {OskPage::Letters, OskPage::Symbols, OskPage::Number, OskPage::Phone, OskPage::Pin}) {
            checkBoard({design, look, place, page, languages, languages});
            checkBoard({design, look, place, page, languages, languages, true});
          }
        }
      }
    }
  }
  {
    // Deck fits a 1280 wide screen.
    const OskBoard lock = oskBoard({.place = OskPlace::Lock});
    TEST_CHECK(lock.w == 1016.0F && lock.h == 296.0F);
    // Over apps its top is a handle, in place of the padding.
    const OskBoard app = oskBoard({.place = OskPlace::App});
    TEST_CHECK(app.w == lock.w && app.h == lock.h + 12.0F);
    TEST_CHECK(app.keys.front().action == OskAction::Move && app.keys.front().w > app.w * 0.9F);
    // Dots: the letters and digits are circles, in straight columns.
    Rig dots(OskPlace::App, OskDesign::Deck, OskLook::Dots);
    TEST_CHECK(dots.model.board().w == 872.0F && dots.model.board().h == 340.0F);
    for (const OskKey& key : dots.model.board().keys) {
      TEST_CHECK(key.kind != OskKeyKind::Letter || (key.w == key.h && key.radius == key.h * 0.5F));
    }
    const auto x = [&dots](std::uint32_t code) { return dots.find(code, OskAction::None, 0)->x; };
    TEST_CHECK(x(KEY_1) == x(KEY_Q) && x(KEY_Q) == x(KEY_A) && x(KEY_W) == x(KEY_Z) && x(KEY_UP) == x(KEY_DOWN));
  }
  checkFunction();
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
