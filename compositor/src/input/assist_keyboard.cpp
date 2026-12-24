#include "input/assist_keyboard.h"

#include "input/input_capture.h"
#include "input/keyboard.h"
#include "input/seat.h"
#include "server/desktop_settings_manager.h"
#include "server/desktop_shell.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <chrono>
#include <linux/input-event-codes.h>
#include <utility>

extern "C" {
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/interfaces/wlr_pointer.h>
}

namespace andromeda {

  namespace {
    constexpr wlr_keyboard_impl kKeyboardImpl{.name = "andromeda-accessibility", .led_update = nullptr};
    constexpr wlr_pointer_impl kPointerImpl{.name = "andromeda-accessibility"};
    // An event older than this carries no usable time.
    constexpr uint32_t kMaxEventAgeMs = 10000;

    uint64_t now() {
      return static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
              .count()
      );
    }

    // The event's 32-bit monotonic time on the clock of now(): a stalled loop keeps how long a key was held.
    uint64_t eventTime(uint32_t timeMsec) {
      const uint64_t current = now();
      const uint32_t age = static_cast<uint32_t>(current) - timeMsec;
      return age <= kMaxEventAgeMs ? current - age : current;
    }

    KeyRole roleFor(xkb_keysym_t sym) {
      switch (sym) {
      case XKB_KEY_Shift_L:
      case XKB_KEY_Shift_R:
        return KeyRole::Shift;
      case XKB_KEY_Control_L:
      case XKB_KEY_Control_R:
        return KeyRole::Control;
      case XKB_KEY_Alt_L:
      case XKB_KEY_Alt_R:
      case XKB_KEY_Meta_L:
      case XKB_KEY_Meta_R:
        return KeyRole::Alt;
      case XKB_KEY_ISO_Level3_Shift:
      case XKB_KEY_Mode_switch:
        return KeyRole::AltGr;
      case XKB_KEY_Super_L:
      case XKB_KEY_Super_R:
      case XKB_KEY_Hyper_L:
      case XKB_KEY_Hyper_R:
        return KeyRole::Super;
      default:
        return KeyRole::Plain;
      }
    }
  } // namespace

  void AssistKeyboard::KeyboardDeleter::operator()(wlr_keyboard* keyboard) const {
    wlr_keyboard_finish(keyboard);
    delete keyboard;
  }

  void AssistKeyboard::PointerDeleter::operator()(wlr_pointer* pointer) const {
    wlr_pointer_finish(pointer);
    delete pointer;
  }

  bool AssistKeyboard::owns(const wlr_keyboard* keyboard) {
    return keyboard != nullptr && keyboard->impl == &kKeyboardImpl;
  }

  AssistKeyboard::AssistKeyboard(Server& server) : m_server(server) {}

  AssistKeyboard::~AssistKeyboard() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void AssistKeyboard::configure(const KeyAssistSettings& settings) {
    run(m_assist.configure(settings));
    // The shell shows which features are on even when nothing else changed.
    publish();
  }

  AssistKey AssistKeyboard::keyFor(const Keyboard& source, uint32_t code) const {
    const wlr_keyboard* keyboard = source.wlr();
    const xkb_keycode_t keycode = code + 8;
    const xkb_layout_index_t layout = xkb_state_key_get_layout(keyboard->xkb_state, keycode);
    const xkb_keysym_t* syms = nullptr;
    const int count = xkb_keymap_key_get_syms_by_level(keyboard->keymap, keycode, layout, 0, &syms);
    const xkb_keysym_t sym = count > 0 ? syms[0] : XKB_KEY_NoSymbol;
    return {
        .source = reinterpret_cast<uintptr_t>(&source),
        .code = code,
        .role = roleFor(sym),
        .exempt = code == KEY_POWER
            || sym == XKB_KEY_XF86PowerOff
            || (sym >= XKB_KEY_XF86Switch_VT_1 && sym <= XKB_KEY_XF86Switch_VT_12),
        .numLock = xkb_state_led_name_is_active(keyboard->xkb_state, XKB_LED_NAME_NUM) > 0,
    };
  }

  bool AssistKeyboard::filter(Keyboard& source, wlr_keyboard_key_event& event) {
    if (source.wlr()->xkb_state == nullptr) {
      return false;
    }
    const bool pressed = event.state == WL_KEYBOARD_KEY_STATE_PRESSED;
    // A release that updates no state is a keyboard going away, not a hand letting go.
    KeyAssistResult result = !pressed && !event.update_state
        ? m_assist.lost(reinterpret_cast<uintptr_t>(&source), event.keycode)
        : m_assist.event(keyFor(source, event.keycode), pressed, eventTime(event.time_msec));
    const bool taken = result.taken;
    if (taken) {
      // A key still waiting, or rejected, wakes the screen too.
      if (pressed) {
        m_server.notifyInputActivity();
      } else {
        m_server.notifyIdleActivity();
      }
      event.update_state = false;
      source.withholdKey(event.keycode, pressed);
    }
    run(std::move(result));
    return taken;
  }

  void AssistKeyboard::pointerButton(const wlr_pointer* pointer, uint32_t button, bool pressed) {
    // The filter already counts the buttons it presses itself.
    if (pointer != m_pointer.get()) {
      run(m_assist.button(button, pressed, now()));
    }
  }

  void AssistKeyboard::sourceRemoved(uintptr_t source) {
    run(m_assist.removeSource(source));
    if (!hasPhysicalKeyboard()) {
      reset();
      m_keyboard.reset();
    }
  }

  void AssistKeyboard::reset() { run(m_assist.reset()); }

  int AssistKeyboard::onTimer(void* data) {
    auto* self = static_cast<AssistKeyboard*>(data);
    self->m_wake.reset();
    self->run(self->m_assist.expired(now()));
    return 0;
  }

  void AssistKeyboard::run(KeyAssistResult result) {
    m_queue.insert(m_queue.end(), result.actions.begin(), result.actions.end());
    if (m_running) {
      return;
    }
    m_running = true;
    for (size_t i = 0; i < m_queue.size(); ++i) {
      const KeyAssistAction action = m_queue[i];
      perform(action);
    }
    m_queue.clear();
    m_running = false;

    const uint32_t latched = m_assist.latched();
    const uint32_t locked = m_assist.locked();
    if (((latched | locked) & ~(m_latched | m_locked)) != 0) {
      // The press that latched is no tap: releasing it later must not run a modifier-only bind.
      m_server.cancelModifierTap();
    }
    if (latched != m_latched || locked != m_locked) {
      m_latched = latched;
      m_locked = locked;
      publish();
    }
    arm();
    retire();
  }

  void AssistKeyboard::perform(const KeyAssistAction& action) {
    switch (action.kind) {
    case KeyAssistAction::Kind::Press:
      if (m_keyboard == nullptr) {
        createKeyboard();
      }
      if (const auto found = std::ranges::find_if(
              m_server.m_keyboards,
              [&action](const auto& keyboard) {
                return reinterpret_cast<uintptr_t>(keyboard.get()) == action.source;
              }
          );
          found != m_server.m_keyboards.end()) {
        keyboardFor(m_keyboard.get())->adoptKeymap(**found);
      }
      sendKey(action.code, true);
      break;
    case KeyAssistAction::Kind::Release:
      sendKey(action.code, false);
      break;
    case KeyAssistAction::Kind::Motion: {
      wlr_pointer& device = pointer();
      wlr_pointer_motion_event motion{
          .pointer = &device,
          .time_msec = static_cast<uint32_t>(now()),
          .delta_x = action.dx,
          .delta_y = action.dy,
          .unaccel_dx = action.dx,
          .unaccel_dy = action.dy,
      };
      wl_signal_emit_mutable(&device.events.motion, &motion);
      wl_signal_emit_mutable(&device.events.frame, nullptr);
      break;
    }
    case KeyAssistAction::Kind::ButtonDown:
      sendButton(action.code, true);
      break;
    case KeyAssistAction::Kind::ButtonUp:
      sendButton(action.code, false);
      break;
    case KeyAssistAction::Kind::Toggle:
      toggle(action);
      break;
    case KeyAssistAction::Kind::SwitchVt:
      m_server.handleVtSwitch(XKB_KEY_XF86Switch_VT_1 + action.code - 1, 0);
      break;
    }
  }

  void AssistKeyboard::sendKey(uint32_t code, bool pressed) {
    if (m_keyboard == nullptr) {
      return;
    }
    wlr_keyboard_key_event event{
        .time_msec = static_cast<uint32_t>(now()),
        .keycode = code,
        .update_state = true,
        .state = pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED,
    };
    wlr_keyboard_notify_key(m_keyboard.get(), &event);
  }

  Keyboard* AssistKeyboard::keyboardFor(const wlr_keyboard* keyboard) const {
    for (const auto& entry : m_server.m_keyboards) {
      if (entry->wlr() == keyboard) {
        return entry.get();
      }
    }
    return nullptr;
  }

  bool AssistKeyboard::hasPhysicalKeyboard() const {
    return std::ranges::any_of(m_server.m_keyboards, [](const auto& keyboard) {
      return !keyboard->virtualDevice() && !owns(keyboard->wlr());
    });
  }

  // The compositor keyboard is added as hardware is, so config, layouts, LEDs and input capture treat it alike.
  void AssistKeyboard::createKeyboard() {
    auto* keyboard = new wlr_keyboard{};
    wlr_keyboard_init(keyboard, &kKeyboardImpl, "Andromeda accessibility keyboard");
    m_keyboard.reset(keyboard);
    m_server.addKeyboard(&keyboard->base);
    m_server.updateSeatCapabilities();
  }

  wlr_pointer& AssistKeyboard::pointer() {
    if (m_pointer == nullptr) {
      auto* device = new wlr_pointer{};
      wlr_pointer_init(device, &kPointerImpl, "Andromeda mouse keys");
      m_pointer.reset(device);
      m_server.addPointer(&device->base);
      m_server.updateSeatCapabilities();
    }
    return *m_pointer;
  }

  void AssistKeyboard::sendButton(uint32_t button, bool pressed) {
    wlr_pointer& device = pointer();
    wlr_pointer_button_event event{
        .pointer = &device,
        .time_msec = static_cast<uint32_t>(now()),
        .button = button,
        .state = pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED,
    };
    wlr_pointer_notify_button(&device, &event);
    wl_signal_emit_mutable(&device.events.frame, nullptr);
  }

  bool AssistKeyboard::shortcutsBlocked() const {
    if (m_server.keyboardShortcutsInhibited()) {
      return true;
    }
    wlr_surface* focused = m_server.seat()->wlr()->keyboard_state.focused_surface;
    const View* view = focused != nullptr ? View::fromSurface(wlr_surface_get_root_surface(focused)) : nullptr;
    return view != nullptr && view->scheduledFullscreen();
  }

  void AssistKeyboard::toggle(const KeyAssistAction& action) {
    if (action.cause == ToggleCause::Shortcut && shortcutsBlocked()) {
      return;
    }
    const bool sticky = action.feature == AssistFeature::StickyKeys;
    if (DesktopSettingsManager* settings = m_server.desktopSettingsManager(); settings != nullptr) {
      settings->write(
          sticky ? "input.accessibility.sticky_keys" : "input.accessibility.slow_keys",
          action.enable ? "true" : "false"
      );
    }
    if (DesktopShell* shell = m_server.desktopShell(); shell != nullptr) {
      shell->sendAccessibilityToggled(action.feature, action.enable);
    }
  }

  void AssistKeyboard::publish() {
    if (DesktopShell* shell = m_server.desktopShell(); shell != nullptr) {
      shell->setAccessibility(m_assist.settings(), m_assist.latched(), m_assist.locked());
    }
  }

  void AssistKeyboard::arm() {
    const std::optional<uint64_t> wake = m_assist.nextWake();
    if (wake == m_wake) {
      return;
    }
    if (m_timer == nullptr) {
      m_timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_server.display()), onTimer, this);
    }
    m_wake = wake;
    if (m_timer == nullptr) {
      return;
    }
    const uint64_t current = now();
    // A delay of zero disarms the source.
    wl_event_source_timer_update(
        m_timer, wake.has_value() ? static_cast<int>(*wake > current ? *wake - current : 1) : 0
    );
  }

  void AssistKeyboard::retire() {
    if (!m_assist.settings().mouseKeys && m_pointer != nullptr) {
      m_pointer.reset();
      m_server.updateSeatCapabilities();
    }
    if (m_keyboard != nullptr && !m_assist.settings().filtering() && m_assist.idle()) {
      m_keyboard.reset();
    }
  }

} // namespace andromeda
