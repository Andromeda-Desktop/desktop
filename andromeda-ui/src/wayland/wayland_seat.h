#pragma once

#include "core/input/key_modifiers.h"
#include "platform/input_events.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <vector>

struct wl_array;
struct wl_keyboard;
struct wl_pointer;
struct wl_seat;
struct wl_surface;
struct wl_touch;
struct wp_cursor_shape_manager_v1;
struct wp_cursor_shape_device_v1;
struct zwp_pointer_gestures_v1;
struct zwp_pointer_gesture_pinch_v1;
struct xkb_compose_state;
struct xkb_compose_table;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;

class WaylandSeat {
public:
  using InputSource = ::InputSource;
  using LockKeysState = ::LockKeysState;

  using PointerEventCallback = std::function<void(const PointerEvent&)>;
  // True on Down: the receiver keeps this finger (TouchEvent).
  using TouchEventCallback = std::function<bool(const TouchEvent&)>;
  using PinchEventCallback = std::function<void(const PinchEvent&)>;
  // wl_pointer.axis_stop: the fingers left the touchpad (continuous sources only), after the frame's axis events.
  using AxisStopCallback = std::function<void(Surface* surface, std::uint32_t axis)>;
  using KeyboardEventCallback = std::function<void(const KeyboardEvent&)>;
  using KeyboardFocusCallback = std::function<void(wl_surface* surface, bool entered)>;
  using RawKeyCallback = std::function<bool(wl_surface* surface, std::uint32_t key, bool pressed)>;
  using KeyboardModifiersCallback = std::function<void(std::uint32_t modifiers)>;
  using LockKeysChangeCallback = std::function<void()>;
  using KeyboardLayoutChangeCallback = std::function<void()>;

  void bind(wl_seat* seat);
  void setCursorShapeManager(wp_cursor_shape_manager_v1* manager);
  void setPointerEventCallback(PointerEventCallback callback);
  void setPointerGestures(zwp_pointer_gestures_v1* gestures);
  void setTouchEventCallback(TouchEventCallback callback);
  void setPinchEventCallback(PinchEventCallback callback);
  void setAxisStopCallback(AxisStopCallback callback);
  void setKeyboardEventCallback(KeyboardEventCallback callback);
  void setKeyboardFocusCallback(KeyboardFocusCallback callback);
  // Sees each key of the keyboard first, before compose and repeat; true takes it.
  void setRawKeyCallback(RawKeyCallback callback) { m_rawKeyCallback = std::move(callback); }
  void setKeyboardModifiersCallback(KeyboardModifiersCallback callback);
  void setLockKeysChangeCallback(LockKeysChangeCallback callback);
  // Fired when the effective xkb layout name changes (group switch or new keymap).
  void setKeyboardLayoutChangeCallback(KeyboardLayoutChangeCallback callback);
  void setCursorShape(std::uint32_t serial, std::uint32_t shape);
  // No cursor over the client's surfaces; shapes set meanwhile show once it is back.
  void setCursorHidden(bool hidden);
  void forgetSurface(wl_surface* surface) noexcept;
  void cleanup();

  [[nodiscard]] std::uint32_t lastSerial() const noexcept { return m_lastSerial; }
  // The last pointer press or touch down: the serial a drag or move must start from.
  [[nodiscard]] std::uint32_t lastPressSerial() const noexcept { return m_lastPressSerial; }
  // The last pointer press, touch down or key press: the user action an activation token stands for.
  [[nodiscard]] std::uint32_t activationSerial() const noexcept { return m_activationSerial; }
  [[nodiscard]] wl_seat* seat() const noexcept { return m_seat; }
  [[nodiscard]] wl_pointer* pointer() const noexcept { return m_pointer; }
  [[nodiscard]] bool hasTouch() const noexcept { return m_touch != nullptr; }

  // Key repeat — driven by KeyRepeatPollSource
  [[nodiscard]] int repeatPollTimeoutMs() const;
  void repeatTick();
  void stopKeyRepeat();

  // Pointer listener entrypoints
  static void handleSeatCapabilities(void* data, wl_seat* seat, std::uint32_t caps);
  static void handleSeatName(void* data, wl_seat* seat, const char* name);
  static void handlePointerEnter(
      void* data, wl_pointer* pointer, std::uint32_t serial, wl_surface* surface, std::int32_t sx, std::int32_t sy
  );
  static void handlePointerLeave(void* data, wl_pointer* pointer, std::uint32_t serial, wl_surface* surface);
  static void
  handlePointerMotion(void* data, wl_pointer* pointer, std::uint32_t time, std::int32_t sx, std::int32_t sy);
  static void handlePointerButton(
      void* data, wl_pointer* pointer, std::uint32_t serial, std::uint32_t time, std::uint32_t button,
      std::uint32_t state
  );
  static void
  handlePointerAxis(void* data, wl_pointer* pointer, std::uint32_t time, std::uint32_t axis, std::int32_t value);
  static void handlePointerAxisSource(void* data, wl_pointer* pointer, std::uint32_t axisSource);
  static void handlePointerAxisStop(void* data, wl_pointer* pointer, std::uint32_t time, std::uint32_t axis);
  static void handlePointerAxisDiscrete(void* data, wl_pointer* pointer, std::uint32_t axis, std::int32_t discrete);
  static void handlePointerAxisValue120(void* data, wl_pointer* pointer, std::uint32_t axis, std::int32_t value120);
  static void handlePointerAxisRelativeDirection(void* data, wl_pointer* pointer, std::uint32_t axis, std::uint32_t direction);
  static void handlePointerFrame(void* data, wl_pointer* pointer);

  // Touch listener entrypoints
  static void handleTouchDown(
      void* data, wl_touch* touch, std::uint32_t serial, std::uint32_t time, wl_surface* surface, std::int32_t id,
      std::int32_t x, std::int32_t y
  );
  static void handleTouchUp(void* data, wl_touch* touch, std::uint32_t serial, std::uint32_t time, std::int32_t id);
  static void
  handleTouchMotion(void* data, wl_touch* touch, std::uint32_t time, std::int32_t id, std::int32_t x, std::int32_t y);
  static void handleTouchFrame(void* data, wl_touch* touch);
  static void handleTouchCancel(void* data, wl_touch* touch);

  void notifyLayoutIfChanged();

  // Keyboard listener entrypoints
  static void handleKeyboardKeymap(void* data, wl_keyboard* keyboard, std::uint32_t format, int fd, std::uint32_t size);
  static void
  handleKeyboardEnter(void* data, wl_keyboard* keyboard, std::uint32_t serial, wl_surface* surface, wl_array* keys);
  static void handleKeyboardLeave(void* data, wl_keyboard* keyboard, std::uint32_t serial, wl_surface* surface);
  static void handleKeyboardKey(
      void* data, wl_keyboard* keyboard, std::uint32_t serial, std::uint32_t time, std::uint32_t key,
      std::uint32_t state
  );
  static void handleKeyboardModifiers(
      void* data, wl_keyboard* keyboard, std::uint32_t serial, std::uint32_t modsDepressed, std::uint32_t modsLatched,
      std::uint32_t modsLocked, std::uint32_t group
  );
  static void handleKeyboardRepeatInfo(void* data, wl_keyboard* keyboard, std::int32_t rate, std::int32_t delay);

  [[nodiscard]] wl_surface* lastPointerSurface() const noexcept { return m_lastPointerSurface; }
  [[nodiscard]] wl_surface* lastKeyboardSurface() const noexcept { return m_lastKeyboardSurface; }
  [[nodiscard]] bool hasPointerPosition() const noexcept { return m_hasPointerPosition; }
  [[nodiscard]] double lastPointerX() const noexcept { return m_lastPointerX; }
  [[nodiscard]] double lastPointerY() const noexcept { return m_lastPointerY; }
  // The keymap text the compositor sent; empty with no keyboard.
  [[nodiscard]] const std::string& keymapText() const noexcept { return m_xkbKeymapData; }
  [[nodiscard]] std::string currentLayoutName() const;
  [[nodiscard]] std::vector<std::string> layoutNames() const;
  [[nodiscard]] LockKeysState lockKeysState() const;
  [[nodiscard]] InputSource lastInputSource() const noexcept { return m_lastInputSource; }
  // Live modifier mask from the xkb state. Unlike KeyboardEvent::modifiers this is readable
  // when no key event is in flight, which drag-time modifiers (Shift to constrain) need.
  [[nodiscard]] std::uint32_t keyboardModifiers() const noexcept;
  // As the keyboard sent them, for a keyboard that repeats this one.
  struct ModifierMasks {
    std::uint32_t depressed = 0;
    std::uint32_t latched = 0;
    std::uint32_t locked = 0;
    std::uint32_t group = 0;
    bool operator==(const ModifierMasks&) const = default;
  };
  [[nodiscard]] ModifierMasks modifierMasks() const noexcept;
  // The ASCII keysym that apps match a shortcut by: the key's in the layout in use, else in the first layout that has
  // one; 0 when none has.
  [[nodiscard]] std::uint32_t shortcutSym(std::uint32_t key) const;

  [[nodiscard]] double userIdleSeconds() const noexcept;

private:
  void bumpUserActivity() noexcept;
  void emitPinch(PinchEvent event);
  void destroyPinch();
  void restorePointerFocus() noexcept;

  using SteadyClock = std::chrono::steady_clock;

  // Pointer
  wl_pointer* m_pointer = nullptr;
  wp_cursor_shape_manager_v1* m_cursorShapeManager = nullptr;
  wp_cursor_shape_device_v1* m_cursorShapeDevice = nullptr;
  zwp_pointer_gestures_v1* m_pointerGestures = nullptr;
  zwp_pointer_gesture_pinch_v1* m_pinch = nullptr;
  wl_surface* m_pinchSurface = nullptr;
  PinchEventCallback m_pinchEventCallback;
  AxisStopCallback m_axisStopCallback;
  std::array<bool, 2> m_pendingAxisStop{};
  std::uint32_t m_pendingAxisStopTime = 0;
  static void deliver(WaylandSeat& self, const PointerEvent& event);
  PointerEventCallback m_pointerEventCallback;
  std::vector<PointerEvent> m_pendingPointerEvents;
  std::uint32_t m_pendingAxisSource = 0;
  // Detent info for an axis, received ahead of the axis event it belongs to.
  struct AxisDetent {
    bool valid = false;
    std::int32_t discrete = 0;
    std::int32_t value120 = 0;
    float lines = 0.0F;
  };
  // Indexed by wl_pointer axis (vertical, horizontal).
  std::array<AxisDetent, 2> m_pendingAxisDetents{};
  std::array<bool, 2> m_pendingAxisInverted{};
  std::array<std::uint32_t, 2> m_axisGestureSerial{};
  wl_surface* m_lastPointerSurface = nullptr;
  std::uint32_t m_pointerEnterSerial = 0;
  std::uint32_t m_lastCursorShape = 0;
  std::uint32_t m_lastCursorShapeSerial = 0;
  bool m_cursorHidden = false;
  double m_lastPointerX = 0.0;
  double m_lastPointerY = 0.0;
  bool m_hasPointerPosition = false;
  // The wl_pointer's own focus. The m_lastPointer* fields above also follow touch contacts (touch is emulated as a
  // pointer); these do not, so pointer events keep their surface and the last* fields fall back to them on touch up.
  wl_surface* m_pointerSurface = nullptr;
  double m_pointerX = 0.0;
  double m_pointerY = 0.0;
  wl_surface* m_lastKeyboardSurface = nullptr;

  // Touch
  wl_touch* m_touch = nullptr;
  std::int32_t m_activeTouchId = -1;
  wl_surface* m_touchSurface = nullptr;
  std::vector<PointerEvent> m_pendingTouchEvents;
  // The fingers the touch receiver took.
  struct TakenTouch {
    std::int32_t id = 0;
    wl_surface* surface = nullptr;
    double x = 0.0;
    double y = 0.0;
  };
  std::vector<TakenTouch> m_takenTouches;
  TouchEventCallback m_touchEventCallback;
  // Sends `phase` for a taken finger; false when the receiver never took it.
  bool forwardTouch(std::int32_t id, TouchEvent::Phase phase, std::uint32_t time);
  void cancelTakenTouches();

  wl_seat* m_seat = nullptr;
  std::uint32_t m_lastSerial = 0;
  std::uint32_t m_lastPressSerial = 0;
  std::uint32_t m_activationSerial = 0;
  InputSource m_lastInputSource = InputSource::None;

  // Keyboard
  wl_keyboard* m_keyboard = nullptr;
  xkb_context* m_xkbContext = nullptr;
  xkb_keymap* m_xkbKeymap = nullptr;
  xkb_state* m_xkbState = nullptr;
  std::string m_xkbKeymapData;
  xkb_compose_table* m_composeTable = nullptr;
  xkb_compose_state* m_composeState = nullptr;
  KeyboardEventCallback m_keyboardEventCallback;
  KeyboardFocusCallback m_keyboardFocusCallback;
  RawKeyCallback m_rawKeyCallback;
  KeyboardModifiersCallback m_keyboardModifiersCallback;
  LockKeysChangeCallback m_lockKeysChangeCallback;
  LockKeysState m_lastLockKeysState;
  KeyboardLayoutChangeCallback m_keyboardLayoutChangeCallback;
  std::string m_lastLayoutName;

  // Key repeat
  SteadyClock::time_point m_lastUserActivitySteady;
  std::int32_t m_repeatRate = 0;    // chars/sec; 0 = no repeat
  std::int32_t m_repeatDelayMs = 0; // initial delay in ms
  KeyboardEvent m_repeatKey;
  bool m_repeatActive = false;
  bool m_repeatInDelay = false;
  SteadyClock::time_point m_repeatNextFire;
};
