#include "settings/key_assist.h"

#include <algorithm>
#include <linux/input-event-codes.h>
#include <numbers>
#include <utility>

namespace andromeda {

  namespace {
    constexpr uint64_t kShiftHoldMs = 8000;
    constexpr uint64_t kShiftTapsMs = 3000;
    constexpr uint64_t kMoveTickMs = 16;
    constexpr uint64_t kMoveRampMs = 1000;
    constexpr uint64_t kMoveMaxStepMs = 100; // a stalled loop must not throw the pointer
    constexpr double kMovePixelsPerSecond = 1600.0; // at speed 1
    constexpr double kMoveStartFraction = 0.1;
    constexpr double kMoveFirstPixels = 4.0; // at speed 1

    size_t index(KeyRole role) { return static_cast<size_t>(role) - 1; }
    KeyRole roleAt(size_t modifier) { return static_cast<KeyRole>(modifier + 1); }

    bool isFunctionKey(uint32_t code, uint32_t& number) {
      if (code >= KEY_F1 && code <= KEY_F10) {
        number = code - KEY_F1 + 1;
        return true;
      }
      if (code == KEY_F11 || code == KEY_F12) {
        number = code - KEY_F11 + 11;
        return true;
      }
      return false;
    }
  } // namespace

  KeyAssist::KeyAssist(TapRuns tapRuns) : m_tapRuns(std::move(tapRuns)), m_chosenButton(BTN_LEFT) {
    m_keys.reserve(16);
  }

  KeyAssist::Pad KeyAssist::padFor(uint32_t code) {
    switch (code) {
    case KEY_KP8:
      return Pad::Up;
    case KEY_KP2:
      return Pad::Down;
    case KEY_KP4:
      return Pad::Left;
    case KEY_KP6:
      return Pad::Right;
    case KEY_KP7:
      return Pad::UpLeft;
    case KEY_KP9:
      return Pad::UpRight;
    case KEY_KP1:
      return Pad::DownLeft;
    case KEY_KP3:
      return Pad::DownRight;
    case KEY_KP5:
      return Pad::Click;
    case KEY_KPSLASH:
      return Pad::ChooseLeft;
    case KEY_KPASTERISK:
      return Pad::ChooseMiddle;
    case KEY_KPMINUS:
      return Pad::ChooseRight;
    case KEY_KPPLUS:
      return Pad::DoubleClick;
    case KEY_KP0:
      return Pad::Hold;
    case KEY_KPDOT:
      return Pad::LetGo;
    default:
      return Pad::None;
    }
  }

  KeyAssist::Key* KeyAssist::find(uintptr_t source, uint32_t code) {
    const auto found = std::ranges::find_if(m_keys, [source, code](const Key& key) {
      return key.source == source && key.code == code;
    });
    return found != m_keys.end() ? &*found : nullptr;
  }

  bool KeyAssist::physicallyHeld(KeyRole role) const {
    return std::ranges::any_of(m_keys, [role](const Key& key) {
      if (key.role != role) {
        return false;
      }
      switch (key.phase) {
      case Phase::Direct:
      case Phase::Held:
      case Phase::Alone:
        return true;
      case Phase::Up:
      case Phase::Waiting:
      case Phase::Bounced:
      case Phase::Dropped:
      case Phase::Pointer:
        return false;
      }
      return false;
    });
  }

  // Down by hand (a waiting key too) or kept down by sticky keys.
  bool KeyAssist::holds(KeyRole role) const {
    return m_modifiers[index(role)].state != Sticky::Free
        || std::ranges::any_of(m_keys, [role](const Key& key) { return key.role == role && key.phase != Phase::Up; });
  }

  KeyAssistResult KeyAssist::event(const AssistKey& key, bool down, uint64_t time) {
    KeyAssistResult result;
    // What was due before this event happens first, so a late loop cannot reorder them.
    expire(time, result);
    if (down) {
      keyDown(key, time, result);
    } else {
      keyUp(key.source, key.code, time, result);
    }
    prune(time);
    return finish(std::move(result));
  }

  void KeyAssist::keyDown(const AssistKey& input, uint64_t time, KeyAssistResult& result) {
    Key* key = find(input.source, input.code);
    if (key != nullptr && key->phase != Phase::Up) {
      // Its release never came.
      forget(*key);
      releaseUnheld(result);
    }
    const bool alone = m_buttons.empty() && m_buttonDown == 0 && std::ranges::all_of(m_keys, [](const Key& other) {
                         return other.phase == Phase::Up;
                       });
    if (key == nullptr) {
      key = &m_keys.emplace_back(Key{.source = input.source, .code = input.code});
    }
    key->role = input.role;
    key->pad = input.numLock ? Pad::None : padFor(input.code);

    if (m_settings.accessibilityShortcuts && input.role == KeyRole::Shift && alone && !input.exempt) {
      m_gesture = Gesture::ShiftDown;
      m_shiftSource = input.source;
      m_shiftCode = input.code;
      m_shiftSince = time;
    } else {
      m_gesture = Gesture::Idle;
      m_tapCount = 0;
    }

    // A chord stays on one keyboard: later keys go where the keys still held went, also across a settings change.
    const bool directModifier = m_out.empty() && std::ranges::any_of(m_keys, [](const Key& other) {
                                  return other.phase == Phase::Direct && other.role != KeyRole::Plain;
                                });
    if (input.exempt || directModifier || (!m_settings.filtering() && m_out.empty())) {
      unalone();
      m_tapped.reset();
      key->phase = Phase::Direct;
      return;
    }
    result.taken = true;
    // The VT switch is never filtered: it does not wait for slow keys.
    uint32_t vt = 0;
    if (isFunctionKey(input.code, vt) && holds(KeyRole::Control) && holds(KeyRole::Alt)) {
      resetInto(result);
      // resetInto() drops the entries that are up, so look the key up again.
      if (Key* pressed = find(input.source, input.code); pressed != nullptr) {
        pressed->phase = Phase::Dropped;
      } else {
        m_keys.push_back(Key{.source = input.source, .code = input.code, .phase = Phase::Dropped});
      }
      result.actions.push_back({.kind = KeyAssistAction::Kind::SwitchVt, .code = vt});
      return;
    }
    if (m_settings.slowKeys) {
      key->phase = Phase::Waiting;
      key->deadline = time + static_cast<uint64_t>(m_settings.slowKeysDelayMs);
      return;
    }
    accept(*key, time, result);
  }

  void KeyAssist::accept(Key& key, uint64_t time, KeyAssistResult& result) {
    if (m_settings.bounceKeys
        && key.released.has_value()
        && time < *key.released + static_cast<uint64_t>(m_settings.bounceKeysDelayMs)) {
      key.phase = Phase::Bounced;
      return;
    }
    if (m_tapped != key.role) {
      m_tapped.reset();
    }
    if (m_settings.mouseKeys && key.pad != Pad::None) {
      unalone();
      key.phase = Phase::Pointer;
      padDown(key, time, result);
      return;
    }
    bool otherSent = false;
    bool otherDown = false;
    for (const Key& other : m_keys) {
      if (&other == &key) {
        continue;
      }
      switch (other.phase) {
      case Phase::Held:
      case Phase::Alone:
        otherSent = true;
        otherDown = true;
        break;
      case Phase::Direct:
      case Phase::Pointer:
        otherDown = true;
        break;
      case Phase::Up:
      case Phase::Waiting:
      case Phase::Bounced:
      case Phase::Dropped:
        break;
      }
    }
    const bool alone = key.role != KeyRole::Plain && !otherDown && m_buttons.empty() && m_buttonDown == 0;
    unalone();
    if (m_settings.stickyKeys && m_settings.stickyKeysOffOnChord && otherSent) {
      m_settings.stickyKeys = false;
      freeModifiers();
      toggle(AssistFeature::StickyKeys, false, ToggleCause::Chord, result);
    }
    key.phase = alone ? Phase::Alone : Phase::Held;
    if (m_settings.stickyKeys && key.role == KeyRole::Plain) {
      spend({.kind = Spender::Kind::Key, .source = key.source, .code = key.code});
    }
    // A latch that ended goes up before this key goes down.
    releaseUnheld(result);
    press(key.code, key.role, key.source, result);
  }

  void KeyAssist::keyUp(uintptr_t source, uint32_t code, uint64_t time, KeyAssistResult& result) {
    Key* key = find(source, code);
    if (key == nullptr || key->phase == Phase::Up) {
      return;
    }
    if (m_gesture == Gesture::ShiftDown && m_shiftSource == source && m_shiftCode == code) {
      m_gesture = Gesture::Idle;
      m_taps[m_tapCount % kTaps] = m_shiftSince;
      ++m_tapCount;
      if (m_tapCount >= kTaps && time - m_taps[m_tapCount % kTaps] <= kShiftTapsMs) {
        m_tapCount = 0;
        toggle(AssistFeature::StickyKeys, !m_settings.stickyKeys, ToggleCause::Shortcut, result);
      }
    }
    result.taken = key->phase != Phase::Direct;
    bool counted = false; // a release that bounce keys measure from
    switch (key->phase) {
    case Phase::Alone:
      if (m_settings.stickyKeys && key->role != KeyRole::Plain) {
        cycle(key->role, key->code, key->source, result);
      }
      counted = true;
      break;
    case Phase::Held:
      endSpender({.kind = Spender::Kind::Key, .source = source, .code = code});
      counted = true;
      break;
    case Phase::Pointer:
    case Phase::Bounced:
      counted = true;
      break;
    case Phase::Up:
    case Phase::Direct:
    case Phase::Waiting:
    case Phase::Dropped:
      break;
    }
    key->phase = Phase::Up;
    if (counted) {
      key->released = time;
    }
    releaseUnheld(result);
  }

  void KeyAssist::cycle(KeyRole role, uint32_t code, uintptr_t source, KeyAssistResult& result) {
    Modifier& modifier = m_modifiers[index(role)];
    switch (modifier.state) {
    case Sticky::Free:
      modifier = {.state = Sticky::Latched, .code = code, .source = source};
      m_tapped = role;
      break;
    case Sticky::Latched:
      if (m_tapped == role && m_tapRuns && m_tapRuns(modifier.code)) {
        modifier.state = Sticky::Free;
        result.actions.push_back({.kind = KeyAssistAction::Kind::Tap, .code = modifier.code});
      } else {
        modifier.state = Sticky::Locked;
      }
      break;
    case Sticky::Locked:
      modifier.state = Sticky::Free;
      break;
    case Sticky::Spent:
      break;
    }
  }

  void KeyAssist::spend(const Spender& spender) {
    for (size_t i = 0; i < kModifiers; ++i) {
      Modifier& modifier = m_modifiers[i];
      switch (modifier.state) {
      case Sticky::Free:
      case Sticky::Locked:
        break;
      case Sticky::Latched:
        // A modifier the user holds goes up when they let go of it.
        if (physicallyHeld(roleAt(i))) {
          modifier.state = Sticky::Free;
        } else {
          modifier.state = Sticky::Spent;
          modifier.spender = spender;
        }
        break;
      case Sticky::Spent:
        if (modifier.spender != spender) {
          modifier.state = Sticky::Free;
        }
        break;
      }
    }
  }

  void KeyAssist::endSpender(const Spender& spender) {
    for (Modifier& modifier : m_modifiers) {
      if (modifier.state == Sticky::Spent && modifier.spender == spender) {
        modifier.state = Sticky::Free;
      }
    }
  }

  void KeyAssist::freeModifiers() {
    for (Modifier& modifier : m_modifiers) {
      modifier.state = Sticky::Free;
    }
  }

  void KeyAssist::unalone() {
    for (Key& key : m_keys) {
      if (key.phase == Phase::Alone) {
        key.phase = Phase::Held;
      }
    }
  }

  bool KeyAssist::moving() const {
    return std::ranges::any_of(m_keys, [](const Key& key) {
      return key.phase == Phase::Pointer && key.pad >= Pad::Up && key.pad <= Pad::DownRight;
    });
  }

  void KeyAssist::move(double pixels, KeyAssistResult& result) const {
    int x = 0;
    int y = 0;
    for (const Key& key : m_keys) {
      if (key.phase != Phase::Pointer) {
        continue;
      }
      switch (key.pad) {
      case Pad::Up:
        --y;
        break;
      case Pad::Down:
        ++y;
        break;
      case Pad::Left:
        --x;
        break;
      case Pad::Right:
        ++x;
        break;
      case Pad::UpLeft:
        --x;
        --y;
        break;
      case Pad::UpRight:
        ++x;
        --y;
        break;
      case Pad::DownLeft:
        --x;
        ++y;
        break;
      case Pad::DownRight:
        ++x;
        ++y;
        break;
      case Pad::None:
      case Pad::Click:
      case Pad::ChooseLeft:
      case Pad::ChooseMiddle:
      case Pad::ChooseRight:
      case Pad::DoubleClick:
      case Pad::Hold:
      case Pad::LetGo:
        break;
      }
    }
    x = std::clamp(x, -1, 1);
    y = std::clamp(y, -1, 1);
    if (x == 0 && y == 0) {
      return;
    }
    const double length = x != 0 && y != 0 ? pixels / std::numbers::sqrt2 : pixels;
    result.actions.push_back({.kind = KeyAssistAction::Kind::Motion, .dx = x * length, .dy = y * length});
  }

  void KeyAssist::padDown(const Key& key, uint64_t time, KeyAssistResult& result) {
    const Spender mouseKey{.kind = Spender::Kind::MouseKey};
    switch (key.pad) {
    case Pad::Up:
    case Pad::Down:
    case Pad::Left:
    case Pad::Right:
    case Pad::UpLeft:
    case Pad::UpRight:
    case Pad::DownLeft:
    case Pad::DownRight: {
      const bool first = std::ranges::none_of(m_keys, [&key](const Key& other) {
        return &other != &key
            && other.phase == Phase::Pointer
            && other.pad >= Pad::Up
            && other.pad <= Pad::DownRight;
      });
      if (first) {
        m_moveStart = time;
        m_moveLast = time;
        move(std::max(1.0, kMoveFirstPixels * m_settings.mouseKeysSpeed), result);
      }
      break;
    }
    case Pad::Click:
      switch (m_grip) {
      case Grip::Free:
        m_grip = Grip::Clicking;
        pressButton(m_chosenButton, result);
        break;
      case Grip::Held:
        m_grip = Grip::Free;
        break;
      case Grip::Clicking:
        break;
      }
      releaseUnheld(result);
      break;
    case Pad::DoubleClick:
      switch (m_grip) {
      case Grip::Free:
        // One spender over both clicks: a latched modifier covers the double click.
        spend(mouseKey);
        releaseUnheldKeys(result);
        for (int click = 0; click < 2; ++click) {
          result.actions.push_back({.kind = KeyAssistAction::Kind::ButtonDown, .code = m_chosenButton});
          result.actions.push_back({.kind = KeyAssistAction::Kind::ButtonUp, .code = m_chosenButton});
        }
        endSpender(mouseKey);
        break;
      case Grip::Held:
        m_grip = Grip::Free;
        break;
      case Grip::Clicking:
        break;
      }
      releaseUnheld(result);
      break;
    case Pad::Hold:
      if (m_grip == Grip::Free) {
        pressButton(m_chosenButton, result);
      }
      m_grip = Grip::Held;
      break;
    case Pad::LetGo:
      m_grip = Grip::Free;
      releaseUnheld(result);
      break;
    case Pad::ChooseLeft:
      m_chosenButton = BTN_LEFT;
      break;
    case Pad::ChooseMiddle:
      m_chosenButton = BTN_MIDDLE;
      break;
    case Pad::ChooseRight:
      m_chosenButton = BTN_RIGHT;
      break;
    case Pad::None:
      break;
    }
  }

  void KeyAssist::pressButton(uint32_t button, KeyAssistResult& result) {
    spend({.kind = Spender::Kind::MouseKey});
    releaseUnheldKeys(result);
    m_buttonDown = button;
    result.actions.push_back({.kind = KeyAssistAction::Kind::ButtonDown, .code = button});
  }

  void KeyAssist::releaseButton(KeyAssistResult& result) {
    result.actions.push_back({.kind = KeyAssistAction::Kind::ButtonUp, .code = m_buttonDown});
    m_buttonDown = 0;
    endSpender({.kind = Spender::Kind::MouseKey});
  }

  void KeyAssist::press(uint32_t code, KeyRole role, uintptr_t source, KeyAssistResult& result) {
    if (std::ranges::any_of(m_out, [code](const OutKey& out) { return out.code == code; })) {
      return;
    }
    m_out.push_back({.code = code, .role = role});
    result.actions.push_back({.kind = KeyAssistAction::Kind::Press, .code = code, .source = source});
  }

  // The release rule: what no key and no modifier holds goes up, plain keys first so they end with the modifier on.
  void KeyAssist::releaseUnheldKeys(KeyAssistResult& result) {
    for (const bool modifiers : {false, true}) {
      for (size_t i = m_out.size(); i > 0; --i) {
        const OutKey out = m_out[i - 1];
        if ((out.role != KeyRole::Plain) != modifiers) {
          continue;
        }
        const bool held = std::ranges::any_of(
                              m_keys,
                              [&out](const Key& key) {
                                return key.code == out.code
                                    && (key.phase == Phase::Held || key.phase == Phase::Alone);
                              }
                          )
            || std::ranges::any_of(m_modifiers, [&out](const Modifier& modifier) {
                 return modifier.state != Sticky::Free && modifier.code == out.code;
               });
        if (!held) {
          result.actions.push_back({.kind = KeyAssistAction::Kind::Release, .code = out.code});
          m_out.erase(m_out.begin() + static_cast<std::ptrdiff_t>(i - 1));
        }
      }
    }
  }

  void KeyAssist::releaseUnheld(KeyAssistResult& result) {
    const bool clickKeyDown = std::ranges::any_of(m_keys, [](const Key& key) {
      return key.phase == Phase::Pointer && key.pad == Pad::Click;
    });
    if (m_grip == Grip::Clicking && !clickKeyDown) {
      m_grip = Grip::Free;
    }
    if (m_grip == Grip::Free && m_buttonDown != 0) {
      releaseButton(result);
    }
    releaseUnheldKeys(result);
  }

  void KeyAssist::toggle(AssistFeature feature, bool enable, ToggleCause cause, KeyAssistResult& result) const {
    result.actions.push_back(
        {.kind = KeyAssistAction::Kind::Toggle, .feature = feature, .enable = enable, .cause = cause}
    );
  }

  KeyAssistResult KeyAssist::button(uint32_t button, bool down, uint64_t time) {
    KeyAssistResult result;
    expire(time, result);
    const Spender spender{.kind = Spender::Kind::Button, .code = button};
    if (down) {
      if (std::ranges::find(m_buttons, button) == m_buttons.end()) {
        m_buttons.push_back(button);
      }
      interrupt();
      if (m_settings.stickyKeys) {
        spend(spender);
      }
    } else {
      std::erase(m_buttons, button);
      endSpender(spender);
    }
    releaseUnheld(result);
    return finish(std::move(result));
  }

  void KeyAssist::interrupt() {
    m_gesture = Gesture::Idle;
    m_tapCount = 0;
    unalone();
    m_tapped.reset();
  }

  void KeyAssist::expire(uint64_t time, KeyAssistResult& result) {
    while (true) {
      Key* due = nullptr;
      for (Key& key : m_keys) {
        if (key.phase == Phase::Waiting && key.deadline <= time && (due == nullptr || key.deadline < due->deadline)) {
          due = &key;
        }
      }
      if (due == nullptr) {
        break;
      }
      accept(*due, due->deadline, result);
    }
    if (m_gesture == Gesture::ShiftDown && m_shiftCode == KEY_RIGHTSHIFT && time >= m_shiftSince + kShiftHoldMs) {
      m_gesture = Gesture::Idle;
      m_tapCount = 0;
      // The hold was a gesture, so letting go latches nothing.
      unalone();
      toggle(AssistFeature::SlowKeys, !m_settings.slowKeys, ToggleCause::Shortcut, result);
    }
    if (moving() && time >= m_moveLast + kMoveTickMs) {
      const uint64_t step = std::min(time - m_moveLast, kMoveMaxStepMs);
      const double ramp = std::min(1.0, static_cast<double>(time - m_moveStart) / static_cast<double>(kMoveRampMs));
      const double speed = m_settings.mouseKeysSpeed
          * kMovePixelsPerSecond
          * (kMoveStartFraction + (1.0 - kMoveStartFraction) * ramp);
      m_moveLast = time;
      move(speed * static_cast<double>(step) / 1000.0, result);
    }
  }

  KeyAssistResult KeyAssist::expired(uint64_t time) {
    KeyAssistResult result;
    expire(time, result);
    prune(time);
    return finish(std::move(result));
  }

  // Keeps only the releases that bounce keys can still measure from.
  void KeyAssist::prune(uint64_t time) {
    std::erase_if(m_keys, [this, time](const Key& key) {
      return key.phase == Phase::Up
          && (!m_settings.bounceKeys
              || !key.released.has_value()
              || time >= *key.released + static_cast<uint64_t>(m_settings.bounceKeysDelayMs));
    });
  }

  KeyAssistResult KeyAssist::configure(const KeyAssistSettings& settings) {
    KeyAssistResult result;
    m_settings = settings;
    if (!m_settings.stickyKeys) {
      // A spent latch still belongs to the key that used it and ends with that key.
      for (Modifier& modifier : m_modifiers) {
        if (modifier.state != Sticky::Spent) {
          modifier.state = Sticky::Free;
        }
      }
    }
    for (Key& key : m_keys) {
      if ((!m_settings.slowKeys && key.phase == Phase::Waiting)
          || (!m_settings.mouseKeys && key.phase == Phase::Pointer)) {
        key.phase = Phase::Dropped;
      }
      if (!m_settings.bounceKeys) {
        key.released.reset();
      }
    }
    if (!m_settings.mouseKeys) {
      m_grip = Grip::Free;
      m_chosenButton = BTN_LEFT;
    }
    if (!m_settings.accessibilityShortcuts) {
      m_gesture = Gesture::Idle;
      m_tapCount = 0;
    }
    std::erase_if(m_keys, [](const Key& key) { return key.phase == Phase::Up && !key.released.has_value(); });
    releaseUnheld(result);
    return finish(std::move(result));
  }

  void KeyAssist::resetInto(KeyAssistResult& result) {
    for (Key& key : m_keys) {
      switch (key.phase) {
      case Phase::Waiting:
      case Phase::Bounced:
      case Phase::Held:
      case Phase::Alone:
      case Phase::Pointer:
        key.phase = Phase::Dropped;
        break;
      // A direct key's release goes the direct way with or without its entry.
      case Phase::Direct:
        key.phase = Phase::Up;
        break;
      case Phase::Up:
      case Phase::Dropped:
        break;
      }
      key.released.reset();
    }
    std::erase_if(m_keys, [](const Key& key) { return key.phase == Phase::Up; });
    freeModifiers();
    m_grip = Grip::Free;
    m_gesture = Gesture::Idle;
    m_tapCount = 0;
    releaseUnheld(result);
  }

  KeyAssistResult KeyAssist::reset() {
    KeyAssistResult result;
    resetInto(result);
    // Other pointer buttons report their own releases, which can go to another VT.
    m_buttons.clear();
    return finish(std::move(result));
  }

  void KeyAssist::forget(Key& key) {
    endSpender({.kind = Spender::Kind::Key, .source = key.source, .code = key.code});
    if (m_gesture == Gesture::ShiftDown && m_shiftSource == key.source && m_shiftCode == key.code) {
      m_gesture = Gesture::Idle;
      m_tapCount = 0;
    }
    key.phase = Phase::Up;
    key.released.reset();
  }

  KeyAssistResult KeyAssist::lost(uintptr_t source, uint32_t code) {
    KeyAssistResult result;
    if (Key* key = find(source, code); key != nullptr && key->phase != Phase::Up) {
      result.taken = key->phase != Phase::Direct;
      forget(*key);
      std::erase_if(m_keys, [](const Key& other) { return other.phase == Phase::Up && !other.released.has_value(); });
      releaseUnheld(result);
    }
    return finish(std::move(result));
  }

  KeyAssistResult KeyAssist::removeSource(uintptr_t source) {
    KeyAssistResult result;
    for (Key& key : m_keys) {
      if (key.source == source) {
        forget(key);
      }
    }
    // A keyboard that goes releases its keys first, which reads as a tap: its latches end with it.
    for (Modifier& modifier : m_modifiers) {
      if (modifier.state == Sticky::Latched && modifier.source == source) {
        modifier.state = Sticky::Free;
      }
    }
    std::erase_if(m_keys, [source](const Key& key) { return key.source == source; });
    releaseUnheld(result);
    return finish(std::move(result));
  }

  std::optional<uint64_t> KeyAssist::nextWake() const {
    std::optional<uint64_t> wake;
    const auto consider = [&wake](uint64_t time) { wake = wake.has_value() ? std::min(*wake, time) : time; };
    for (const Key& key : m_keys) {
      if (key.phase == Phase::Waiting) {
        consider(key.deadline);
      }
    }
    if (m_gesture == Gesture::ShiftDown && m_shiftCode == KEY_RIGHTSHIFT) {
      consider(m_shiftSince + kShiftHoldMs);
    }
    if (moving()) {
      consider(m_moveLast + kMoveTickMs);
    }
    return wake;
  }

  KeyAssistResult KeyAssist::finish(KeyAssistResult result) {
    result.wake = nextWake();
    return result;
  }

  uint32_t KeyAssist::latched() const {
    uint32_t mask = 0;
    for (size_t i = 0; i < kModifiers; ++i) {
      if (m_modifiers[i].state == Sticky::Latched) {
        mask |= uint32_t{1} << i;
      }
    }
    return mask;
  }

  uint32_t KeyAssist::locked() const {
    uint32_t mask = 0;
    for (size_t i = 0; i < kModifiers; ++i) {
      if (m_modifiers[i].state == Sticky::Locked) {
        mask |= uint32_t{1} << i;
      }
    }
    return mask;
  }

  bool KeyAssist::idle() const {
    return m_out.empty()
        && m_buttonDown == 0
        && latched() == 0
        && locked() == 0
        && std::ranges::all_of(m_keys, [](const Key& key) {
             return key.phase == Phase::Up || key.phase == Phase::Direct;
           });
  }

} // namespace andromeda
