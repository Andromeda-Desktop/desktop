#include "shell/osk/osk_model.h"

#include "core/input/key_modifiers.h"
#include "util/secure_wipe.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <linux/input-event-codes.h>
#include <numbers>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  // Two taps on Shift within this lock it.
  constexpr auto kDoubleTap = std::chrono::milliseconds(400);
  constexpr auto kRepeatDelay = std::chrono::milliseconds(400);
  constexpr auto kRepeatInterval = std::chrono::milliseconds(40);

  constexpr auto kRingDelay = std::chrono::milliseconds(380);
  // Closer to the ring's centre than this, the finger picks nothing.
  constexpr float kRingHub = 34.0F;
  // The order around the ring, from the top.
  constexpr std::array<char32_t, 12> kVowelSigns{
      0x093E, 0x093F, 0x0940, 0x0941, 0x0942, 0x0947, 0x0948, 0x094B, 0x094C, 0x0902, 0x0901, 0x094D,
  };

  bool isConsonant(std::uint32_t utf32) { return utf32 >= 0x0915 && utf32 <= 0x0939; }

  // On the lock and login screens only these repeat; in an app the app repeats a held key itself, as with a real
  // keyboard.
  bool repeats(std::uint32_t code) {
    return code == KEY_BACKSPACE || code == KEY_DELETE || code == KEY_LEFT || code == KEY_RIGHT;
  }

  // A key of the symbols page that no English key types carries only its character.
  std::uint32_t symFor(char32_t character) {
    return character < 0x100 ? static_cast<std::uint32_t>(character)
                             : 0x01000000U | static_cast<std::uint32_t>(character);
  }

} // namespace

void OskModel::rebuild() {
  m_in.languages = m_keymap.count() > 1;
  m_in.wide = false;
  if (m_in.design == OskDesign::Pocket && m_layout > 0) {
    // Nepali has a letter on the slash key; a Latin layout has the slash itself.
    m_in.wide = m_keymap.symbol(m_layout, KEY_SLASH, false).utf32 > 0x7F;
  }
  m_board = oskBoard(m_in);
}

void OskModel::changed() {
  if (m_host.changed) {
    m_host.changed();
  }
}

void OskModel::setBoard(OskDesign design, OskLook look, OskPlace place) {
  if (m_in.design == design && m_in.look == look && m_in.place == place) {
    return;
  }
  reset();
  m_in.design = design;
  m_in.look = look;
  m_in.place = place;
  rebuild();
  changed();
}

void OskModel::keymapChanged() {
  reset();
  m_layout = 0;
  rebuild();
  changed();
}

void OskModel::reset() {
  while (!m_held.empty()) {
    // Only the key goes up: a finger on Hide must not hide it again.
    m_held.back().action = OskAction::None;
    release(m_held.back().contact);
  }
  m_shift = {};
  m_ctrl = {};
  m_alt = {};
  m_super = {};
  m_caps = false;
  m_ring.reset();
  m_keymap.resetCompose();
  if (m_in.symbols) {
    m_in.symbols = false;
    rebuild();
  }
  changed();
}

void OskModel::setPrivate(bool secret) {
  m_private = secret;
  if (secret && m_ring.has_value()) {
    m_ring.reset();
    changed();
  }
}

OskModel::Modifier* OskModel::modifier(OskAction action) noexcept {
  switch (action) {
  case OskAction::Shift:
    return &m_shift;
  case OskAction::Ctrl:
    return &m_ctrl;
  case OskAction::Alt:
    return &m_alt;
  case OskAction::Super:
    return &m_super;
  default:
    return nullptr;
  }
}

std::uint32_t OskModel::modifiers() const noexcept {
  return (m_shift.latch != Latch::Off ? KeyMod::Shift : 0U)
      | (m_ctrl.latch != Latch::Off ? KeyMod::Ctrl : 0U)
      | (m_alt.latch != Latch::Off ? KeyMod::Alt : 0U)
      | (m_super.latch != Latch::Off ? KeyMod::Super : 0U);
}

bool OskModel::shifted(OskKeymap::Symbol plain) const {
  const bool shift = m_shift.latch != Latch::Off;
  // Caps Lock turns letters only.
  return m_caps && OskKeymap::upper(plain).sym != plain.sym ? !shift : shift;
}

bool OskModel::shortcut() const noexcept { return (modifiers() & ~KeyMod::Shift) != 0; }

std::size_t OskModel::typingLayout() const {
  constexpr std::uint32_t kLatinEnd = 0x250;
  return shortcut() && m_keymap.symbol(m_layout, KEY_A, false).utf32 >= kLatinEnd ? 0 : m_layout;
}

OskKeymap::Symbol OskModel::symbol(const OskKey& key) const {
  if (key.character != 0) {
    return {symFor(key.character), static_cast<std::uint32_t>(key.character)};
  }
  const std::size_t layout = typingLayout();
  return m_keymap.symbol(layout, key.code, shifted(m_keymap.symbol(layout, key.code, false)));
}

OskKeymap::Symbol OskModel::other(const OskKey& key) const {
  if (key.character != 0) {
    return {};
  }
  const std::size_t layout = typingLayout();
  return m_keymap.symbol(layout, key.code, !shifted(m_keymap.symbol(layout, key.code, false)));
}

bool OskModel::lit(const OskKey& key) const noexcept {
  switch (key.action) {
  case OskAction::Caps:
    return m_caps;
  case OskAction::Symbols:
    return m_in.symbols;
  case OskAction::Shift:
    // Pocket has no Caps key: Shift shows it.
    return m_shift.latch != Latch::Off || (m_caps && m_in.design == OskDesign::Pocket);
  case OskAction::Ctrl:
    return m_ctrl.latch != Latch::Off;
  case OskAction::Alt:
    return m_alt.latch != Latch::Off;
  case OskAction::Super:
    return m_super.latch != Latch::Off;
  default:
    return false;
  }
}

bool OskModel::held(std::size_t index) const noexcept {
  return std::ranges::any_of(m_held, [index](const Held& held) { return held.index == index; });
}

bool OskModel::holds(Contact contact) const noexcept {
  return std::ranges::any_of(m_held, [contact](const Held& held) { return held.contact == contact; });
}

bool OskModel::moves(Contact contact) const noexcept {
  return std::ranges::any_of(m_held, [contact](const Held& held) {
    return held.contact == contact && held.action == OskAction::Move;
  });
}

void OskModel::toggle(Modifier& modifier, Clock::time_point now, bool locks) {
  const bool again = now - modifier.pressed <= kDoubleTap;
  modifier.pressed = now;
  modifier.chorded = false;
  switch (modifier.latch) {
  case Latch::Off:
    modifier.latch = Latch::Once;
    break;
  case Latch::Once:
    modifier.latch = again && locks ? Latch::Locked : Latch::Off;
    break;
  case Latch::Locked:
    modifier.latch = Latch::Off;
    break;
  }
}

void OskModel::act(OskAction action, Clock::time_point now) {
  switch (action) {
  case OskAction::Shift:
    // Two quick taps are Caps Lock: letters in capitals, digits as they are.
    if (m_caps && m_in.design == OskDesign::Pocket) {
      m_caps = false;
      m_shift = {};
      break;
    }
    toggle(m_shift, now, true);
    if (m_shift.latch == Latch::Locked) {
      m_shift = {};
      m_caps = true;
    }
    break;
  case OskAction::Caps:
    m_caps = !m_caps;
    break;
  case OskAction::Ctrl:
  case OskAction::Alt:
    toggle(*modifier(action), now, true);
    break;
  case OskAction::Super: {
    // A second tap sends Super alone, which opens the launcher.
    const bool alone = m_super.latch != Latch::Off;
    toggle(m_super, now, false);
    if (alone && m_host.key) {
      OskKeyEvent event{.code = KEY_LEFTMETA, .sym = XKB_KEY_Super_L, .pressed = true, .layout = m_layout};
      m_host.key(event);
      event.pressed = false;
      m_host.key(event);
    }
    break;
  }
  case OskAction::Language:
    m_layout = (m_layout + 1) % std::max<std::size_t>(1, m_keymap.count());
    m_keymap.resetCompose();
    rebuild();
    break;
  case OskAction::Symbols:
    m_in.symbols = !m_in.symbols;
    rebuild();
    break;
  case OskAction::Emoji:
  case OskAction::Hide:
  case OskAction::Move:
  case OskAction::None:
    break;
  }
}

void OskModel::spendLatches() {
  for (const OskAction action : {OskAction::Shift, OskAction::Ctrl, OskAction::Alt, OskAction::Super}) {
    Modifier& spent = *modifier(action);
    if (std::ranges::any_of(m_held, [action](const Held& held) { return held.action == action; })) {
      // A finger is still on it: it stays down for the keys after this one.
      spent.chorded = true;
    } else if (spent.latch == Latch::Once) {
      spent.latch = Latch::Off;
    }
  }
}

void OskModel::lift(Held& held) {
  if (held.sent && m_host.key) {
    held.event.pressed = false;
    held.event.repeat = false;
    m_host.key(held.event);
  }
  util::secureWipe(&held.event, sizeof(held.event));
}

bool OskModel::press(Contact contact, float x, float y, Clock::time_point now) {
  release(contact);
  const int hit = oskKeyAt(m_board, x, y);
  if (hit < 0) {
    return false;
  }
  const auto index = static_cast<std::size_t>(hit);
  // A copy: Language and Symbols replace the board.
  const OskKey key = m_board.keys[index];
  if (key.action != OskAction::None) {
    m_held.push_back({.contact = contact, .index = index, .action = key.action, .event = {}, .repeat = {}, .ring = {}});
    act(key.action, now);
    changed();
    return true;
  }

  Held held{
      .contact = contact,
      .index = index,
      .event = {.code = key.code, .modifiers = modifiers(), .layout = typingLayout()},
      .repeat = {},
      .ring = {},
  };
  OskKeymap::Symbol symbol = this->symbol(key);
  const bool shortcut = this->shortcut();
  bool ready = true;
  if ((held.event.modifiers & ~KeyMod::Shift) == 0) {
    // Caps Lock reaches an app as the Shift that types the same capital.
    held.event.modifiers = shifted(m_keymap.symbol(m_layout, key.code, false)) ? KeyMod::Shift : 0U;
  }
  if (key.character != 0) {
    // A symbol goes out as the English key that types it, so an app gets a real key.
    const auto at = m_keymap.find(0, key.character);
    held.event.code = at.has_value() ? at->code : 0;
    held.event.modifiers = (held.event.modifiers & ~KeyMod::Shift) | (at.has_value() && at->shift ? KeyMod::Shift : 0U);
    held.event.layout = 0;
  } else if (m_in.place != OskPlace::App) {
    // An app composes dead keys itself. A password that waits for the second key shows no dot yet.
    if (const auto composed = m_keymap.compose(symbol)) {
      symbol = *composed;
    } else {
      ready = false;
    }
  }
  held.event.sym = symbol.sym;
  held.event.utf32 = symbol.utf32;
  if (ready) {
    if (m_in.place != OskPlace::App && repeats(key.code)) {
      held.repeat = now + kRepeatDelay;
    }
    m_held.push_back(held);
    spendLatches();
    // The host may hide the keyboard or unlock on this key: nothing after this line may touch the list.
    Held& last = m_held.back();
    last.sent = m_host.key != nullptr;
    OskKeyEvent event = last.event;
    event.pressed = true;
    // A letter that opens a ring is typed whole now: held down, it would repeat in the app.
    const bool rings = m_in.place == OskPlace::App && !m_private && !shortcut && !signs(symbol).empty();
    if (rings) {
      last.ring = now + kRingDelay;
      last.sent = false;
    }
    if (m_host.key) {
      m_host.key(event);
      if (rings) {
        event.pressed = false;
        m_host.key(event);
      }
    }
    util::secureWipe(&event, sizeof(event));
  } else {
    m_held.push_back(held);
    spendLatches();
  }
  util::secureWipe(&held.event, sizeof(held.event));
  changed();
  return true;
}

void OskModel::release(Contact contact) {
  const auto it = std::ranges::find(m_held, contact, &Held::contact);
  if (it == m_held.end()) {
    return;
  }
  Held held = *it;
  util::secureWipe(&it->event, sizeof(it->event));
  m_held.erase(it);
  if (m_ring.has_value() && m_ring->contact == contact) {
    const Ring ring = *std::exchange(m_ring, std::nullopt);
    typeSign(ring);
  }
  if (Modifier* released = modifier(held.action); released != nullptr && released->chorded) {
    released->latch = Latch::Off;
    released->chorded = false;
  }
  lift(held);
  changed();
  // Hides when the finger lifts, so what the keyboard uncovers never gets the rest of the tap.
  if (held.action == OskAction::Hide && m_host.hide) {
    m_host.hide();
  } else if (held.action == OskAction::Emoji && m_host.emoji) {
    m_host.emoji();
  }
}

std::vector<OskModel::Ring::Sign> OskModel::signs(OskKeymap::Symbol letter) const {
  std::vector<Ring::Sign> out;
  if (!isConsonant(letter.utf32)) {
    return out;
  }
  for (const char32_t sign : kVowelSigns) {
    if (const auto key = m_keymap.find(m_layout, sign)) {
      out.push_back({.key = *key, .symbol = m_keymap.symbol(m_layout, key->code, key->shift)});
    }
  }
  return out;
}

void OskModel::openRing(const Held& held) {
  const OskKey& key = m_board.keys[held.index];
  const auto within = [](float at, float size) {
    return size < 2.0F * Ring::kRadius ? size * 0.5F : std::clamp(at, Ring::kRadius, size - Ring::kRadius);
  };
  const OskKeymap::Symbol letter{.sym = held.event.sym, .utf32 = held.event.utf32};
  m_ring = Ring{
      .contact = held.contact,
      .x = within(key.x + key.w * 0.5F, m_board.w),
      .y = within(key.y + key.h * 0.5F, m_board.h),
      .letter = letter,
      .signs = signs(letter),
  };
}

void OskModel::typeSign(const Ring& ring) {
  if (ring.picked < 0 || !m_host.key) {
    return;
  }
  const Ring::Sign& sign = ring.signs[static_cast<std::size_t>(ring.picked)];
  OskKeyEvent event{
      .code = sign.key.code,
      .sym = sign.symbol.sym,
      .utf32 = sign.symbol.utf32,
      .modifiers = sign.key.shift ? KeyMod::Shift : 0U,
      .pressed = true,
      .layout = m_layout,
  };
  m_host.key(event);
  event.pressed = false;
  m_host.key(event);
}

void OskModel::motion(Contact contact, float x, float y) {
  if (!m_ring.has_value() || m_ring->contact != contact) {
    return;
  }
  const float dx = x - m_ring->x;
  const float dy = y - m_ring->y;
  int picked = -1;
  if (std::hypot(dx, dy) > kRingHub) {
    const auto count = static_cast<float>(m_ring->signs.size());
    const float turns = (std::atan2(dy, dx) + std::numbers::pi_v<float> * 0.5F) / (2.0F * std::numbers::pi_v<float>);
    const int size = static_cast<int>(m_ring->signs.size());
    picked = ((static_cast<int>(std::lround(turns * count)) % size) + size) % size;
  }
  if (picked != m_ring->picked) {
    m_ring->picked = picked;
    changed();
  }
}

std::optional<OskModel::Clock::time_point> OskModel::repeatAt() const noexcept {
  std::optional<Clock::time_point> next;
  for (const Held& held : m_held) {
    for (const auto& due : {held.repeat, held.ring}) {
      if (due.has_value() && (!next.has_value() || *due < *next)) {
        next = due;
      }
    }
  }
  return next;
}

void OskModel::tick(Clock::time_point now) {
  // The host may change the list on each key, so look it up again after every one.
  std::vector<Contact> due;
  for (Held& held : m_held) {
    if (held.ring.has_value() && *held.ring <= now) {
      held.ring.reset();
      if (!m_private && !m_ring.has_value()) {
        openRing(held);
        changed();
      }
    }
  }
  for (const Held& held : m_held) {
    if (held.repeat.has_value() && *held.repeat <= now) {
      due.push_back(held.contact);
    }
  }
  for (const Contact contact : due) {
    const auto it = std::ranges::find(m_held, contact, &Held::contact);
    if (it == m_held.end() || !m_host.key) {
      continue;
    }
    it->repeat = now + kRepeatInterval;
    OskKeyEvent event = it->event;
    event.pressed = true;
    event.repeat = true;
    m_host.key(event);
  }
}
