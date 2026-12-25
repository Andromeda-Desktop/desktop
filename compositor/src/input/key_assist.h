#pragma once

#include "output/zoom_view.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace andromeda {

  // input.accessibility.
  struct KeyAssistSettings {
    bool stickyKeys = false;
    bool stickyKeysOffOnChord = false;
    bool slowKeys = false;
    int slowKeysDelayMs = 500;
    bool bounceKeys = false;
    int bounceKeysDelayMs = 300;
    bool mouseKeys = false;
    double mouseKeysSpeed = 0.5;
    bool accessibilityShortcuts = true;
    bool hoverClick = false;
    int hoverClickDelayMs = 1000;
    bool largeText = false; // large text under the pointer
    bool screenReader = false;
    ZoomSettings zoom; // input.accessibility.zoom*, the magnifier's

    [[nodiscard]] bool filtering() const { return stickyKeys || slowKeys || bounceKeys || mouseKeys; }
    bool operator==(const KeyAssistSettings&) const = default;
  };

  // What a key is to sticky keys. The order of the modifiers gives their bits in latched() and locked().
  enum class KeyRole : uint8_t { Plain, Shift, Control, Alt, AltGr, Super };

  struct AssistKey {
    uintptr_t source = 0; // the keyboard
    uint32_t code = 0;    // evdev
    KeyRole role = KeyRole::Plain;
    bool exempt = false; // never filtered: the power key
    bool numLock = false;
  };

  enum class AssistFeature : uint8_t { StickyKeys, SlowKeys };
  enum class ToggleCause : uint8_t { Shortcut, Chord };

  struct KeyAssistAction {
    enum class Kind : uint8_t { Press, Release, Motion, ButtonDown, ButtonUp, Toggle, SwitchVt, Tap };
    Kind kind = Kind::Press;
    // Press, Release: evdev key. ButtonDown, ButtonUp: evdev button. SwitchVt: the VT. Tap: the latched modifier key
    // whose tap bind runs with the Release that follows.
    uint32_t code = 0;
    uintptr_t source = 0; // Press: the keyboard whose keymap the key belongs to.
    double dx = 0;
    double dy = 0;
    AssistFeature feature = AssistFeature::StickyKeys;
    bool enable = false;
    ToggleCause cause = ToggleCause::Shortcut;
  };

  struct KeyAssistResult {
    std::vector<KeyAssistAction> actions;
    std::optional<uint64_t> wake; // when to call expired()
    bool taken = false;           // the key belongs to the filter, not to the direct path
  };

  // Slow, bounce, sticky and mouse keys, in that order, and the two Shift gestures; times are monotonic milliseconds.
  class KeyAssist {
  public:
    // Whether a lone tap of the modifier key held down as `code` runs a bind now.
    using TapRuns = std::function<bool(uint32_t code)>;

    explicit KeyAssist(TapRuns tapRuns = {});

    [[nodiscard]] KeyAssistResult event(const AssistKey& key, bool down, uint64_t time);
    // A pointer button that is not one of the mouse keys.
    [[nodiscard]] KeyAssistResult button(uint32_t button, bool down, uint64_t time);
    // Other input, such as a scroll or a touch: held keys are part of a chord, not a tap or a shortcut gesture.
    void interrupt();
    [[nodiscard]] KeyAssistResult expired(uint64_t time);
    [[nodiscard]] KeyAssistResult configure(const KeyAssistSettings& settings);
    // Releases everything, latched and locked modifiers too.
    [[nodiscard]] KeyAssistResult reset();
    // The key is gone without the user letting go of it: nothing latches.
    [[nodiscard]] KeyAssistResult lost(uintptr_t source, uint32_t code);
    [[nodiscard]] KeyAssistResult removeSource(uintptr_t source);

    [[nodiscard]] const KeyAssistSettings& settings() const { return m_settings; }
    // Bits by KeyRole: Shift 1, Control 2, Alt 4, AltGr 8, Super 16.
    [[nodiscard]] uint32_t latched() const;
    [[nodiscard]] uint32_t locked() const;
    // No key or button is down on the filter's side and nothing is latched or locked.
    [[nodiscard]] bool idle() const;
    // A mouse key moves the pointer or holds its button.
    [[nodiscard]] bool pointing() const { return moving() || m_grip != Grip::Free; }
    // When to call expired() next.
    [[nodiscard]] std::optional<uint64_t> nextWake() const;

  private:
    enum class Phase : uint8_t {
      Up,      // remembered for bounce keys only
      Direct,  // down on the direct path
      Waiting, // down, slow keys have not accepted it
      Bounced, // down, rejected by bounce keys
      Dropped, // down, its release reaches nobody
      Held,    // down and sent
      Alone,   // a sent modifier with no other key or button since
      Pointer, // down, acting as a mouse key
    };
    enum class Pad : uint8_t {
      None,
      Up,
      Down,
      Left,
      Right,
      UpLeft,
      UpRight,
      DownLeft,
      DownRight,
      Click,
      ChooseLeft,
      ChooseMiddle,
      ChooseRight,
      DoubleClick,
      Hold,
      LetGo,
    };
    struct Key {
      uintptr_t source = 0;
      uint32_t code = 0;
      KeyRole role = KeyRole::Plain;
      Pad pad = Pad::None;
      Phase phase = Phase::Up;
      uint64_t deadline = 0;            // Waiting
      std::optional<uint64_t> released = std::nullopt; // when it last went up, for bounce keys
    };

    enum class Sticky : uint8_t {
      Free,
      Latched,
      Locked,
      Spent, // a key or button used the latch and is still down
    };
    struct Spender {
      enum class Kind : uint8_t { Key, Button, MouseKey };
      Kind kind = Kind::Key;
      uintptr_t source = 0;
      uint32_t code = 0;
      bool operator==(const Spender&) const = default;
    };
    struct Modifier {
      Sticky state = Sticky::Free;
      uint32_t code = 0;    // the key kept down
      uintptr_t source = 0; // the keyboard that latched it
      Spender spender = {};
    };

    enum class Grip : uint8_t { Free, Clicking, Held }; // the mouse keys' button
    enum class Gesture : uint8_t { Idle, ShiftDown };

    static constexpr size_t kModifiers = 5;
    static constexpr size_t kTaps = 5;

    struct OutKey {
      uint32_t code = 0;
      KeyRole role = KeyRole::Plain;
    };

    [[nodiscard]] static Pad padFor(uint32_t code);
    [[nodiscard]] Key* find(uintptr_t source, uint32_t code);
    [[nodiscard]] bool holds(KeyRole role) const;
    [[nodiscard]] bool physicallyHeld(KeyRole role) const;
    [[nodiscard]] bool moving() const;

    void keyDown(const AssistKey& input, uint64_t time, KeyAssistResult& result);
    void keyUp(uintptr_t source, uint32_t code, uint64_t time, KeyAssistResult& result);
    // Past slow keys: bounce keys, then mouse keys or sticky keys.
    void accept(Key& key, uint64_t time, KeyAssistResult& result);
    void expire(uint64_t time, KeyAssistResult& result);
    void forget(Key& key);
    void prune(uint64_t time);
    void unalone();
    void cycle(KeyRole role, uint32_t code, uintptr_t source, KeyAssistResult& result);
    void spend(const Spender& spender);
    void endSpender(const Spender& spender);
    void freeModifiers();

    void padDown(const Key& key, uint64_t time, KeyAssistResult& result);
    void move(double pixels, KeyAssistResult& result) const;
    void pressButton(uint32_t button, KeyAssistResult& result);
    void releaseButton(KeyAssistResult& result);

    void press(uint32_t code, KeyRole role, uintptr_t source, KeyAssistResult& result);
    void releaseUnheld(KeyAssistResult& result);
    void releaseUnheldKeys(KeyAssistResult& result);
    void resetInto(KeyAssistResult& result);
    void toggle(AssistFeature feature, bool enable, ToggleCause cause, KeyAssistResult& result) const;
    [[nodiscard]] KeyAssistResult finish(KeyAssistResult result);

    TapRuns m_tapRuns;
    std::optional<KeyRole> m_tapped; // latched by a tap with no other key or button since
    KeyAssistSettings m_settings;
    std::vector<Key> m_keys;
    std::vector<OutKey> m_out; // keys down on the filter's side, in press order
    std::array<Modifier, kModifiers> m_modifiers{};
    std::vector<uint32_t> m_buttons; // other pointer buttons down

    Grip m_grip = Grip::Free;
    uint32_t m_buttonDown = 0;
    uint32_t m_chosenButton = 0;
    uint64_t m_moveStart = 0;
    uint64_t m_moveLast = 0;

    Gesture m_gesture = Gesture::Idle;
    uintptr_t m_shiftSource = 0;
    uint32_t m_shiftCode = 0;
    uint64_t m_shiftSince = 0;
    std::array<uint64_t, kTaps> m_taps{};
    size_t m_tapCount = 0;
  };

} // namespace andromeda
