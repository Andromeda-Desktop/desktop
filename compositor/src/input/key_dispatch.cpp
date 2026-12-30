#include "input/key_dispatch.h"

#include "assist/text_input.h"
#include "chrome/quit_confirm.h"
#include "core/log.h"
#include "core/session_state.h"
#include "input/assist_keyboard.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/input_capture.h"
#include "input/large_text_reader.h"
#include "input/mac_edit_chord.h"
#include "input/screen_reader.h"
#include "input/seat.h"
#include "input/shortcut_keysym.h"
#include "input/text_typing.h"
#include "model/overlay_port.h"
#include "overview/overview.h"
#include "overview/snap_assist.h"
#include "overview/snap_flyout.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "seat/desktop_settings_manager.h"
#include "seat/global_shortcut_service.h"
#include "seat/keybinds.h"
#include "seat/keyboard.h"
#include "seat/keyboard_layout.h"
#include "seat/keyboards.h"
#include "settings/input_settings.h"
#include "shell_link/desktop_shell.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <ctime>
#include <optional>
#include <set>
#include <span>
#include <utility>

namespace andromeda {

  // What the stages after Activity know of the key.
  struct KeyContext {
    const xkb_keysym_t* syms = nullptr;
    int nsyms = 0;
    uint32_t rawSym = XKB_KEY_NoSymbol;
    bool modifierOnly = false;
    uint32_t modifiers = 0;
    std::optional<Keybind> tap; // the action of a lone modifier this release completes
  };

  namespace {
    constexpr Logger kLog("keyboard");
    constexpr wlr_keyboard_impl kTypedKeymapImpl{.name = "typed text", .led_update = nullptr};

    // A keymap as clients take it: wlroots writes it into the descriptor they map. Never a device of the seat.
    class ClientKeymap {
    public:
      explicit ClientKeymap(const std::string& text) {
        wlr_keyboard_init(&m_keyboard, &kTypedKeymapImpl, kTypedKeymapImpl.name);
        xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
        xkb_keymap* keymap = context != nullptr
            ? xkb_keymap_new_from_string(context, text.c_str(), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS)
            : nullptr;
        m_ready = keymap != nullptr && wlr_keyboard_set_keymap(&m_keyboard, keymap);
        xkb_keymap_unref(keymap);
        xkb_context_unref(context);
      }
      ~ClientKeymap() { wlr_keyboard_finish(&m_keyboard); }
      ClientKeymap(const ClientKeymap&) = delete;
      ClientKeymap& operator=(const ClientKeymap&) = delete;

      [[nodiscard]] bool ready() const { return m_ready; }
      [[nodiscard]] const wlr_keyboard& wlr() const { return m_keyboard; }

    private:
      wlr_keyboard m_keyboard{};
      bool m_ready = false;
    };
  } // namespace

  KeyDispatch::KeyDispatch(const PolicyContext& context) : m_context(context) {
    const auto take = [this](KeyStage slot, KeyResult (KeyDispatch::*stage)(KeyEvent&)) {
      m_pipeline.set(slot, [this, stage](KeyEvent& event) { return (this->*stage)(event); });
    };
    take(KeyStage::BeforeDesktop, &KeyDispatch::beforeDesktopStage);
    take(KeyStage::AccessibilityFilter, &KeyDispatch::accessibilityStage);
    take(KeyStage::LargeText, &KeyDispatch::largeTextStage);
    take(KeyStage::HeldShortcut, &KeyDispatch::heldShortcutStage);
    take(KeyStage::CapturedVirtual, &KeyDispatch::capturedVirtualStage);
    take(KeyStage::Activity, &KeyDispatch::activityStage);
    take(KeyStage::Confirmation, &KeyDispatch::confirmationStage);
    take(KeyStage::InputCapture, &KeyDispatch::inputCaptureStage);
    take(KeyStage::LockPending, &KeyDispatch::lockPendingStage);
    take(KeyStage::ScreenReader, &KeyDispatch::screenReaderStage);
    take(KeyStage::EditShortcuts, &KeyDispatch::editShortcutStage);
    take(KeyStage::Bindings, &KeyDispatch::bindingsStage);
    take(KeyStage::InputMethodGrab, &KeyDispatch::inputMethodStage);
    take(KeyStage::FocusedClient, &KeyDispatch::focusedClientStage);
  }

  void KeyDispatch::key(Keyboard& keyboard, wlr_keyboard_key_event& event) {
    m_context.parts.cursor->flushMotion();
    KeyContext context;
    KeyEvent keyEvent{
        .time_msec = event.time_msec,
        .keycode = event.keycode,
        .state = event.state,
        .keyboard = &keyboard,
        .device = &event,
        .context = &context,
    };
    m_pipeline.run(keyEvent);
    // A modifier-only action runs after its release reaches the focused
    // client, so opening a surface cannot strand the old focus with Mod held.
    if (context.tap.has_value()) {
      m_context.keybinds.executeKeybindAction(*context.tap, KeybindSource::Input);
    }
  }

  void KeyDispatch::removed(Keyboard& keyboard) {
    const PolicyParts& parts = m_context.parts;
    const auto source = reinterpret_cast<uintptr_t>(&keyboard);
    const bool physical = !keyboard.virtualDevice() && !AssistKeyboard::owns(keyboard.wlr());
    if (parts.screenReader != nullptr) {
      parts.screenReader->forget(keyboard);
    }
    if (parts.inputCapture != nullptr) {
      parts.inputCapture->removeKeyboard(keyboard.wlr());
    }
    if (parts.globalShortcuts != nullptr) {
      parts.globalShortcuts->removeKeyboard(source);
    }
    // A keyboard that leaves may take held keys with it.
    if (parts.largeText != nullptr) {
      parts.largeText->reset();
    }
    std::erase_if(m_keysBeforeDesktop, [&keyboard](const auto& key) { return key.first == &keyboard; });
    m_context.keyboards.remove(&keyboard);
    // Last: it can take the accessibility keyboard away, which comes back through here.
    if (physical && parts.assistKeyboard != nullptr) {
      parts.assistKeyboard->sourceRemoved(source);
    }
  }

  void KeyDispatch::prepareInputCapture(Keyboard& keyboard, bool ending) {
    keyboard.cancelRepeat();
    // The capture client receives the releases, so held release actions end now.
    keyboard.endReleaseBinds();
    if (ending) {
      for (size_t index = 0; index < keyboard.wlr()->num_keycodes; ++index) {
        keyboard.consumed().insert(keyboard.wlr()->keycodes[index]);
      }
      return;
    }
    if (wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab(keyboard); grab != nullptr) {
      for (size_t index = 0; index < keyboard.wlr()->num_keycodes; ++index) {
        const uint32_t keycode = keyboard.wlr()->keycodes[index];
        if (!keyboard.consumed().contains(keycode)) {
          wlr_input_method_keyboard_grab_v2_send_key(grab, 0, keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
        }
      }
      wlr_keyboard_modifiers neutral{};
      wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &neutral);
    }
  }

  void KeyDispatch::modifiers(Keyboard& keyboard) {
    // A client gets the pointer's move before the key that came after it.
    m_context.parts.cursor->flushMotion();
    if (InputCapture* capture = m_context.parts.inputCapture.get();
        capture != nullptr && (capture->capabilities() & 1U) != 0) {
      if (!keyboard.syncingLayout() && !m_context.keyboards.syncingLocks() && !keyboard.virtualDevice()) {
        m_context.keyboards.rememberInputSource(keyboard);
      }
      if (!keyboard.virtualDevice()) {
        capture->captureModifiers(keyboard.wlr());
      }
      return;
    }
    wlr_seat* seat = m_context.parts.seat->wlr();
    if (keyboard.syncingLayout() || m_context.keyboards.syncingLocks()) {
      m_context.keyboards.refreshLeds();
      // A config reload can remap the seat's current keyboard to a differently
      // ordered matching group. Forward that current state, but never select or
      // forward a sibling keyboard merely because it was synchronized.
      if (wlr_seat_get_keyboard(seat) == keyboard.wlr()) {
        wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab(keyboard);
        if (grab != nullptr) {
          wlr_input_method_keyboard_grab_v2_set_keyboard(grab, keyboard.wlr());
          wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &keyboard.wlr()->modifiers);
        } else {
          wlr_seat_keyboard_notify_modifiers(seat, &keyboard.wlr()->modifiers);
        }
        m_context.parts.seat->notifyPointerModifiers();
      }
      return;
    }
    const bool covered = m_context.requests.desktopCovered();
    if (!keyboard.virtualDevice() && m_context.parts.eisInput != nullptr && !covered) {
      m_context.parts.eisInput->updateModifiers(keyboard.wlr()->modifiers);
    }
    m_context.keyboards.rememberInputSource(keyboard);
    keyboard.cancelRepeat();
    m_context.requests.notifyIdleActivity();
    wlr_input_method_keyboard_grab_v2* grab = covered ? nullptr : activeInputMethodGrab(keyboard);
    if (grab != nullptr) {
      wlr_input_method_keyboard_grab_v2_set_keyboard(grab, keyboard.wlr());
      wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &keyboard.wlr()->modifiers);
    } else {
      wlr_seat_set_keyboard(seat, keyboard.wlr());
      wlr_seat_keyboard_notify_modifiers(seat, &keyboard.wlr()->modifiers);
    }
    // A grabbed keyboard may differ from the seat keyboard. Only forward
    // masks belonging to the keymap already sent to pointer clients.
    if (wlr_seat_get_keyboard(seat) == keyboard.wlr()) {
      m_context.parts.seat->notifyPointerModifiers();
    }
    m_context.parts.cursor->refreshInteractiveCursor();
    if (keyboard.takeLayoutChange()) {
      m_context.keyboards.layoutChanged(&keyboard);
    }
    // Virtual keyboards (paste, input methods, remote input) hold no lock state of their own.
    if (DesktopShell* shell = m_context.parts.desktopShell.get(); shell != nullptr && !keyboard.virtualDevice()) {
      shell->setLockKeys(
          xkb_state_led_name_is_active(keyboard.wlr()->xkb_state, XKB_LED_NAME_CAPS) > 0,
          xkb_state_led_name_is_active(keyboard.wlr()->xkb_state, XKB_LED_NAME_NUM) > 0,
          xkb_state_led_name_is_active(keyboard.wlr()->xkb_state, XKB_LED_NAME_SCROLL) > 0
      );
    }
  }

  std::optional<uint32_t> KeyDispatch::injectKeysym(Keyboard& keyboard, xkb_keysym_t keysym, uint32_t state) {
    xkb_keymap* keymap = keyboard.wlr()->keymap;
    if (keymap == nullptr || inputCaptureOwnsKeyboard()) {
      return std::nullopt;
    }
    const std::optional<TypedKey> key =
        keyForKeysym(keymap, xkb_state_serialize_layout(keyboard.wlr()->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE), keysym);
    if (!key) {
      return std::nullopt;
    }
    // The client derives the keysym from the modifiers it last received, so a key above the base level needs its
    // level's modifiers around it.
    if (key->mods == 0) {
      injectKeycode(keyboard, key->keycode, state);
      return key->keycode;
    }
    wlr_keyboard_modifiers shifted = keyboard.wlr()->modifiers;
    shifted.depressed |= key->mods;
    sendSeatModifiers(keyboard, shifted);
    injectKeycode(keyboard, key->keycode, state);
    sendSeatModifiers(keyboard, keyboard.wlr()->modifiers);
    return key->keycode;
  }

  void KeyDispatch::typeText(Keyboard& keyboard, std::string_view text) {
    m_context.parts.cursor->flushMotion();
    wlr_seat* seat = m_context.parts.seat->wlr();
    wlr_surface* focused = seat->keyboard_state.focused_surface;
    if (keyboard.wlr()->keymap == nullptr || focused == nullptr || inputCaptureOwnsKeyboard()) {
      kLog.debug("insert_text dropped: no window to type into, or the keyboard is captured");
      return;
    }
    // An X11 client looks a key up in whatever keymap the X server holds by then, and Xwayland applies the keymap that
    // follows the text before it processes the keys: a temporary keymap types wrong characters there.
    const bool x11 = wlr_xwayland_surface_try_from_wlr_surface(focused) != nullptr;
    const TypingPlan plan = planTyping(
        keyboard.wlr()->keymap, xkb_state_serialize_layout(keyboard.wlr()->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE), text,
        !x11
    );
    if (!plan.dropped.empty()) {
      kLog.debug(
          "insert_text dropped {} characters: {}", plan.dropped.size(),
          x11 ? "not in the keymap, which an X11 window needs" : "no key types them"
      );
    }
    m_context.requests.notifyInputActivity();
    wlr_seat_set_keyboard(seat, keyboard.wlr());
    for (const TypedRun& run : plan.runs) {
      typeRun(keyboard, run);
    }
    // What the user holds or has locked, as before the text.
    wlr_seat_keyboard_notify_modifiers(seat, &keyboard.wlr()->modifiers);
    m_context.requests.notifyIdleActivity();
    if (View* view = View::fromSurface(focused); view != nullptr) {
      view->ping();
    }
  }

  // Straight to the focused client, with only the modifiers each key's level needs: finished text never passes a bind
  // or the input method.
  void KeyDispatch::typeRun(Keyboard& keyboard, const TypedRun& run) {
    wlr_seat* seat = m_context.parts.seat->wlr();
    wlr_seat_client* client = seat->keyboard_state.focused_client;
    if (client == nullptr) {
      return;
    }
    const auto sendKeymap = [client](const wlr_keyboard& keyboard) {
      wl_resource* resource = nullptr;
      wl_resource_for_each(resource, &client->keyboards) {
        wl_keyboard_send_keymap(resource, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, keyboard.keymap_fd, keyboard.keymap_size);
      }
    };
    // wlroots makes the descriptor clients map; this keyboard is never a device of the seat.
    std::optional<ClientKeymap> temporary;
    xkb_layout_index_t layout = xkb_state_serialize_layout(keyboard.wlr()->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    if (!run.keymap.empty()) {
      temporary.emplace(run.keymap);
      if (!temporary->ready()) {
        kLog.warn("insert_text dropped {} characters: their keymap does not compile", run.keys.size());
        return;
      }
      sendKeymap(temporary->wlr());
      layout = 0;
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const auto time = static_cast<uint32_t>(now.tv_sec * 1000 + now.tv_nsec / 1000000);
    std::optional<xkb_mod_mask_t> sent;
    for (const TypedKey& key : run.keys) {
      if (sent != key.mods) {
        const wlr_keyboard_modifiers modifiers{.depressed = key.mods, .latched = 0, .locked = 0, .group = layout};
        wlr_seat_keyboard_notify_modifiers(seat, &modifiers);
        sent = key.mods;
      }
      wlr_seat_keyboard_notify_key(seat, time, key.keycode, WL_KEYBOARD_KEY_STATE_PRESSED);
      wlr_seat_keyboard_notify_key(seat, time, key.keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
    }
    if (temporary) {
      sendKeymap(*keyboard.wlr());
    }
  }

  bool KeyDispatch::inputCaptureOwnsKeyboard() const {
    const InputCapture* capture = m_context.parts.inputCapture.get();
    return capture != nullptr && (capture->active() || (capture->capabilities() & 1U) != 0);
  }

  void KeyDispatch::injectKeycode(Keyboard& keyboard, uint32_t keycode, uint32_t state) {
    if (inputCaptureOwnsKeyboard()) {
      return;
    }
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
      m_context.requests.notifyInputActivity();
    } else {
      m_context.requests.notifyIdleActivity();
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    KeyEvent event{
        .time_msec = static_cast<uint32_t>(now.tv_sec * 1000 + now.tv_nsec / 1000000),
        .keycode = keycode,
        .state = state,
        .keyboard = &keyboard,
    };
    m_pipeline.runAfterBindings(event);
    // The key event above goes first, as for a physical key; then the seat modifier state follows a modifier key.
    const xkb_keysym_t* syms = nullptr;
    const int nsyms = xkb_state_key_get_syms(keyboard.wlr()->xkb_state, keycode + 8, &syms);
    if (nsyms > 0 && syms[0] >= XKB_KEY_Shift_L && syms[0] <= XKB_KEY_Hyper_R) {
      xkb_state* xkb = keyboard.wlr()->xkb_state;
      xkb_state_update_key(xkb, keycode + 8, state == WL_KEYBOARD_KEY_STATE_PRESSED ? XKB_KEY_DOWN : XKB_KEY_UP);
      wlr_keyboard_notify_modifiers(
          keyboard.wlr(), xkb_state_serialize_mods(xkb, XKB_STATE_MODS_DEPRESSED),
          xkb_state_serialize_mods(xkb, XKB_STATE_MODS_LATCHED), xkb_state_serialize_mods(xkb, XKB_STATE_MODS_LOCKED),
          xkb_state_serialize_layout(xkb, XKB_STATE_LAYOUT_LOCKED)
      );
    }
  }

  void KeyDispatch::sendSeatModifiers(Keyboard& keyboard, wlr_keyboard_modifiers modifiers) {
    if (wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab(keyboard); grab != nullptr) {
      wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &modifiers);
    } else {
      wlr_seat_keyboard_notify_modifiers(m_context.parts.seat->wlr(), &modifiers);
    }
  }

  KeyResult KeyDispatch::beforeDesktopStage(KeyEvent& event) {
    Keyboard& keyboard = *event.keyboard;
    const std::pair<const Keyboard*, uint32_t> key{&keyboard, event.keycode};
    const bool covered = m_context.requests.desktopCovered();
    if (event.state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      if (m_keysBeforeDesktop.erase(key) == 0) {
        return KeyResult::Pass;
      }
      keyboard.consumed().erase(event.keycode);
      return KeyResult::Consume;
    }
    if (!covered) {
      return KeyResult::Pass;
    }
    m_context.requests.notifyInputActivity();
    // The keyboard's enter lists every held key that is not consumed.
    keyboard.consumed().insert(event.keycode);
    m_keysBeforeDesktop.insert(key);
    const xkb_keysym_t* syms = nullptr;
    const int count = xkb_state_key_get_syms(keyboard.wlr()->xkb_state, event.keycode + 8, &syms);
    for (int i = 0; i < count; ++i) {
      if (m_context.keybinds.handleVtSwitch(syms[i], m_context.keyboards.modifiers(true))) {
        // Every release lands on the other VT.
        m_keysBeforeDesktop.clear();
        m_context.keyboards.forgetConsumedKeycodes();
        break;
      }
    }
    return KeyResult::Consume;
  }

  KeyResult KeyDispatch::accessibilityStage(KeyEvent& event) {
    // Virtual keyboards are never filtered; what the filter lets through comes back on its own keyboard.
    Keyboard& keyboard = *event.keyboard;
    AssistKeyboard* assist = m_context.parts.assistKeyboard.get();
    const bool taken = assist != nullptr
        && !keyboard.virtualDevice()
        && !AssistKeyboard::owns(keyboard.wlr())
        && assist->filter(keyboard, *event.device);
    return taken ? KeyResult::Consume : KeyResult::Pass;
  }

  KeyResult KeyDispatch::largeTextStage(KeyEvent& event) {
    // Every key the seat is given, also one a binding takes; an input method only mirrors them.
    if (LargeTextReader* largeText = m_context.parts.largeText.get();
        largeText != nullptr && !m_context.parts.inputMethodRelay->ownsKeyboard(event.keyboard->wlr())) {
      largeText->key(*event.keyboard, *event.device);
    }
    return KeyResult::Pass;
  }

  KeyResult KeyDispatch::heldShortcutStage(KeyEvent& event) {
    // Before any stage that takes the key, so a held global shortcut always ends. The press is in the keyboard's
    // consumed keys, which keeps this release from the client on every path.
    if (GlobalShortcutService* shortcuts = m_context.parts.globalShortcuts.get();
        shortcuts != nullptr && event.state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      shortcuts->release(reinterpret_cast<uintptr_t>(event.keyboard), event.keycode, event.time_msec);
    }
    return KeyResult::Pass;
  }

  KeyResult KeyDispatch::capturedVirtualStage(KeyEvent& event) {
    const InputCapture* capture = m_context.parts.inputCapture.get();
    if (capture == nullptr || (capture->capabilities() & 1U) == 0 || !event.keyboard->virtualDevice()) {
      return KeyResult::Pass;
    }
    event.keyboard->withholdKey(event.keycode, event.state == WL_KEYBOARD_KEY_STATE_PRESSED);
    return KeyResult::Consume;
  }

  KeyResult KeyDispatch::activityStage(KeyEvent& event) {
    Keyboard& keyboard = *event.keyboard;
    m_context.keyboards.rememberInputSource(keyboard);
    if (event.state == WL_KEYBOARD_KEY_STATE_PRESSED) {
      m_context.requests.notifyInputActivity();
    } else {
      m_context.requests.notifyIdleActivity();
    }

    KeyContext& context = *event.context;
    xkb_state* state = keyboard.wlr()->xkb_state;
    const uint32_t keycode = event.keycode + 8;
    context.nsyms = xkb_state_key_get_syms(state, keycode, &context.syms);
    context.rawSym = rawShortcutKeysym(xkb_state_get_keymap(state), keycode, xkb_state_key_get_layout(state, keycode));
    context.modifierOnly =
        context.nsyms > 0 && context.syms[0] >= XKB_KEY_Shift_L && context.syms[0] <= XKB_KEY_Hyper_R;
    // An XF86 key can arrive from a dedicated hotkey device while its modifiers are held on the main keyboard. Match
    // against the combined seat-wide state so those chords behave like keys on one device.
    context.modifiers = m_context.keyboards.modifiers(true);
    return KeyResult::Pass;
  }

  KeyResult KeyDispatch::confirmationStage(KeyEvent& event) {
    const QuitConfirm* confirm = m_context.parts.quitConfirm.get();
    if (confirm == nullptr
        || !confirm->visible()
        || !event.keyboard->virtualDevice()
        || confirm->acceptsVirtualKeyboard()) {
      return KeyResult::Pass;
    }
    event.keyboard->withholdKey(event.keycode, event.state == WL_KEYBOARD_KEY_STATE_PRESSED);
    return KeyResult::Consume;
  }

  KeyResult KeyDispatch::inputCaptureStage(KeyEvent& event) {
    InputCapture* capture = m_context.parts.inputCapture.get();
    if (capture == nullptr || !capture->active()) {
      return KeyResult::Pass;
    }
    Keyboard& keyboard = *event.keyboard;
    const KeyContext& context = *event.context;
    keyboard.cancelRepeat();
    const bool pressed = event.state == WL_KEYBOARD_KEY_STATE_PRESSED;
    if (!keyboard.virtualDevice() && pressed) {
      const std::span<const xkb_keysym_t> syms(
          context.syms, context.nsyms > 0 ? static_cast<size_t>(context.nsyms) : 0
      );
      const bool escape =
          (context.modifiers & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)) == (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)
          && std::ranges::contains(syms, XKB_KEY_Escape);
      bool vt = false;
      for (size_t index = 0; index < syms.size() && !escape; ++index) {
        vt = m_context.keybinds.handleVtSwitch(syms[index], context.modifiers) || vt;
      }
      if (escape || vt) {
        capture->suspend();
        keyboard.consumed().insert(event.keycode);
        return KeyResult::Consume;
      }
    }
    if ((capture->capabilities() & 1U) == 0) {
      return KeyResult::Pass;
    }
    keyboard.withholdKey(event.keycode, pressed);
    if (!keyboard.virtualDevice()) {
      capture->captureKey(event.time_msec, keyboard.wlr(), event.keycode, pressed);
    }
    return KeyResult::Consume;
  }

  KeyResult KeyDispatch::lockPendingStage(KeyEvent& event) {
    // A password typed right after the lock request must not land in the window that still has the focus. Releases go
    // on, so no key stays held there.
    if (!m_context.requests.lockPending() || event.state != WL_KEYBOARD_KEY_STATE_PRESSED) {
      return KeyResult::Pass;
    }
    event.keyboard->cancelRepeat();
    event.keyboard->consumed().insert(event.keycode);
    return KeyResult::Consume;
  }

  KeyResult KeyDispatch::screenReaderStage(KeyEvent& event) {
    // The screen reader comes before bindings and apps. The ways out of a reader that hangs are never its to take.
    ScreenReader* reader = m_context.parts.screenReader.get();
    Keyboard& keyboard = *event.keyboard;
    if (reader == nullptr || keyboard.virtualDevice()) {
      return KeyResult::Pass;
    }
    const KeyContext& context = *event.context;
    const std::span<const xkb_keysym_t> keys(context.syms, context.nsyms > 0 ? static_cast<size_t>(context.nsyms) : 0);
    const bool reserved = std::ranges::any_of(keys, [&](xkb_keysym_t sym) {
      const Keybind* bind = m_context.keybinds.matchKeybind(sym, context.rawSym, context.modifiers);
      return Keybinds::vtSwitchTarget(sym, context.modifiers) != 0
          || (bind != nullptr && bind->action == KeybindAction::ScreenReaderToggle);
    });
    if (!reader->key(keyboard, *event.device, context.modifiers, reserved)) {
      return KeyResult::Pass;
    }
    const bool pressed = event.state == WL_KEYBOARD_KEY_STATE_PRESSED;
    if (pressed) {
      keyboard.cancelRepeat();
      m_context.keybinds.cancelModifierTap();
    }
    keyboard.withholdKey(event.keycode, pressed);
    return KeyResult::Consume;
  }

  KeyResult KeyDispatch::editShortcutStage(KeyEvent& event) {
    Keyboard& keyboard = *event.keyboard;
    if (event.state != WL_KEYBOARD_KEY_STATE_PRESSED
        || !inputSettings().macEditShortcuts
        || event.context->modifierOnly
        || m_context.keybinds.keyboardShortcutsInhibited()) {
      return KeyResult::Pass;
    }
    // A recorded chord, a modal confirmation and the snap pickers take their keys in the bindings stage.
    const DesktopSettingsManager* recorder = m_context.parts.desktopSettings.get();
    const QuitConfirm* confirm = m_context.parts.quitConfirm.get();
    const SnapFlyout* flyout = m_context.parts.snapFlyout.get();
    const SnapAssist* assist = m_context.parts.snapAssist.get();
    if ((recorder != nullptr && recorder->capturingChord())
        || (confirm != nullptr && confirm->visible())
        || (flyout != nullptr && flyout->active())
        || (assist != nullptr && assist->active())) {
      return KeyResult::Pass;
    }
    wlr_seat* seat = m_context.parts.seat->wlr();
    View* view = seat->keyboard_state.focused_surface != nullptr
        ? View::fromSurface(seat->keyboard_state.focused_surface)
        : nullptr;
    if (view == nullptr) {
      return KeyResult::Pass;
    }
    const char* appId = view->appId();
    const uint32_t modifiers = event.context->modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    const std::optional<uint32_t> chord =
        macEditChordModifiers(event.context->rawSym, modifiers, isTerminalAppId(appId != nullptr ? appId : ""));
    if (!chord.has_value()) {
      return KeyResult::Pass;
    }
    // Super alone opens the launcher on release; this chord used it.
    m_context.keybinds.cancelModifierTap();
    keyboard.cancelRepeat();
    // A tap with the chord's modifiers, then the real state again: the window never repeats the key, and a Super
    // released before the key cannot leave Ctrl held.
    xkb_keymap* keymap = keyboard.wlr()->keymap;
    xkb_mod_mask_t depressed = 1U << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_CTRL);
    if ((*chord & WLR_MODIFIER_SHIFT) != 0) {
      depressed |= 1U << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_SHIFT);
    }
    wlr_keyboard_modifiers sent = keyboard.wlr()->modifiers;
    sent.depressed = depressed;
    sent.latched = 0;
    wlr_seat_set_keyboard(seat, keyboard.wlr());
    wlr_seat_keyboard_notify_modifiers(seat, &sent);
    wlr_seat_keyboard_notify_key(seat, event.time_msec, event.keycode, WL_KEYBOARD_KEY_STATE_PRESSED);
    wlr_seat_keyboard_notify_key(seat, event.time_msec, event.keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
    wlr_seat_keyboard_notify_modifiers(seat, &keyboard.wlr()->modifiers);
    view->ping();
    // The bindings stage drops the physical release.
    keyboard.consumed().insert(event.keycode);
    return KeyResult::Consume;
  }

  KeyResult KeyDispatch::bindingsStage(KeyEvent& keyEvent) {
    Keyboard& keyboard = *keyEvent.keyboard;
    const KeyEvent* event = &keyEvent;
    const KeyContext& ctx = *keyEvent.context;
    const xkb_keysym_t* syms = ctx.syms;
    const int nsyms = ctx.nsyms;
    const uint32_t rawSym = ctx.rawSym;
    const bool modifierOnly = ctx.modifierOnly;
    const uint32_t modifiers = ctx.modifiers;
    wlr_seat* seat = m_context.parts.seat->wlr();
    bool handled = false;
    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
      if (!modifierOnly && nsyms > 0) {
        m_context.parts.cursor->noteTyping();
      }
      // IME echoes must not cancel the original key's pending tap. While Settings records a chord, a lone modifier
      // is part of that chord and must not arm its own bind.
      const DesktopSettingsManager* recorder = m_context.parts.desktopSettings.get();
      if (recorder != nullptr && recorder->capturingChord()) {
        m_context.keybinds.cancelModifierTap();
      } else if (!m_context.parts.inputMethodRelay->ownsKeyboard(keyboard.wlr())) {
        m_context.keybinds.armModifierTap(
            &keyboard, event->keycode, std::span<const uint32_t>(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0),
            modifiers
        );
      }
      keyboard.cancelRepeat();
      bool vtSwitched = false;
      for (int i = 0; i < nsyms; ++i) {
        if (m_context.keybinds.handleVtSwitch(syms[i], modifiers)) {
          vtSwitched = true;
          handled = true;
        }
      }
      // Modal confirmation consumes non-modifier presses before binds or clients.
      // Enter or a matching action confirms; input capture can also offer R to
      // remember approval. Modifier-only presses keep held chords intact.
      bool confirmationConsumed = false;
      if (QuitConfirm* confirm = m_context.parts.quitConfirm.get(); confirm != nullptr && confirm->visible()) {
        if (!modifierOnly) {
          bool confirmed = false;
          bool remember = false;
          for (int i = 0; i < nsyms; ++i) {
            confirmed = confirmed || syms[i] == XKB_KEY_Return || syms[i] == XKB_KEY_KP_Enter;
            if (!keyboard.virtualDevice() && confirm->canRemember() && (syms[i] == XKB_KEY_r || syms[i] == XKB_KEY_R)) {
              confirmed = true;
              remember = true;
            }
          }
          // Repeating the quit action or any target-changing screencast action confirms its corresponding panel.
          // matchKeybind mirrors handleKeybind without running the action, so the pending screencast command remains
          // the one whose warning is visible.
          for (int i = 0; i < nsyms && !confirmed; ++i) {
            const Keybind* matched = m_context.keybinds.matchKeybind(syms[i], rawSym, modifiers);
            if (matched == nullptr) {
              continue;
            }
            if (confirm->kind() == QuitConfirm::Kind::SessionQuit) {
              confirmed = matched->action == KeybindAction::SessionQuit;
            } else if (confirm->kind() == QuitConfirm::Kind::ScreenCastDynamic) {
              confirmed = matched->action == KeybindAction::ScreenCastSetOutput
                  || matched->action == KeybindAction::ScreenCastSetWindow
                  || matched->action == KeybindAction::ScreenCastFollowWindow
                  || matched->action == KeybindAction::ScreenCastFollowOutput;
            }
          }
          if (confirmed && !confirm->takesYes()) {
            // A key meant for the window under the panel: no answer, and the window does not get it.
          } else if (confirmed) {
            if (confirm->kind() == QuitConfirm::Kind::SessionQuit) {
              m_context.requests.requestSessionExit();
            } else if (confirm->kind() == QuitConfirm::Kind::InputEmulation) {
              m_context.requests.confirmInputEmulation();
            } else if (
                confirm->kind() == QuitConfirm::Kind::InputCapture || confirm->kind() == QuitConfirm::Kind::RemoteInput
            ) {
              m_context.requests.confirmInputCapture(remember);
            } else if (confirm->kind() == QuitConfirm::Kind::GlobalShortcuts) {
              m_context.parts.globalShortcuts->approvalEnter();
            } else if (confirm->kind() == QuitConfirm::Kind::LayerShell) {
              m_context.requests.confirmLayerShellAccess(remember);
            } else {
              m_context.requests.confirmScreenCastDynamic();
            }
          } else {
            m_context.requests.dismissConfirmation();
          }
          handled = true;
          confirmationConsumed = true;
        }
      }
      // The Snap Layouts flyout holds the keyboard while open: arrows, Enter and Escape drive it, any other key closes
      // it and goes on to binds and clients. A key that is a bind (Super+Left, Alt+Tab) goes to the bind: the flyout
      // and assist step aside for it.
      if (!modifierOnly && nsyms > 0 && m_context.keybinds.matchKeybind(syms[0], rawSym, modifiers) != nullptr) {
        m_context.model.ports.overlay->dismissSnapChrome();
      }
      if (!confirmationConsumed && !modifierOnly && nsyms > 0 && !m_context.model.session.locked()) {
        if (SnapFlyout* flyout = m_context.parts.snapFlyout.get();
            flyout != nullptr && flyout->active() && flyout->key(syms[0])) {
          keyboard.consumed().insert(event->keycode);
          handled = true;
          confirmationConsumed = true;
        } else if (
            SnapAssist* assist = m_context.parts.snapAssist.get();
            assist != nullptr && assist->active() && assist->key(syms[0])
        ) {
          keyboard.consumed().insert(event->keycode);
          handled = true;
          confirmationConsumed = true;
        }
      }
      // Escape ends a dictation and goes no further; with Ctrl, Alt or Super it is a shortcut of its own.
      if (InputMethodRelay* relay = m_context.parts.inputMethodRelay.get(); !confirmationConsumed
          && relay->dictating()
          && (modifiers & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO)) == 0
          && !relay->ownsKeyboard(keyboard.wlr())
          && std::ranges::contains(std::span(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0), XKB_KEY_Escape)) {
        relay->endDictation();
        handled = true;
        confirmationConsumed = true;
      }
      // Escape calls off a drag. The apps cannot: a drag keeps every key from them. Ctrl, Shift and Alt pick what a
      // drop does, so they may be held.
      if (!confirmationConsumed
          && (modifiers & WLR_MODIFIER_LOGO) == 0
          && std::ranges::contains(std::span(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0), XKB_KEY_Escape)) {
        // The end of a drag can hand the keyboard to a window, whose enter must not list this key as held.
        keyboard.consumed().insert(event->keycode);
        if (m_context.parts.seat->cancelPointerDrag()) {
          handled = true;
          confirmationConsumed = true;
        } else {
          keyboard.consumed().erase(event->keycode);
        }
      }
      // A settings app recording a chord takes the press before any bind can fire on it.
      bool captured = false;
      if (!confirmationConsumed && !modifierOnly && nsyms > 0 && !m_context.model.session.locked()) {
        if (DesktopSettingsManager* settings = m_context.parts.desktopSettings.get();
            settings != nullptr && settings->capturingChord()) {
          keyboard.consumed().insert(event->keycode);
          settings->captureChord(rawSym != XKB_KEY_NoSymbol ? rawSym : syms[0], modifiers);
          handled = true;
          captured = true;
        }
      }
      std::optional<Keybind> matched;
      if (!confirmationConsumed && !captured) {
        for (int i = 0; i < nsyms; ++i) {
          // The action can move focus, and the enter it sends must already know
          // this press is consumed, or the incoming surface is handed a held key
          // whose release never comes.
          keyboard.consumed().insert(event->keycode);
          std::optional<Keybind> result = m_context.keybinds.handleKeybind(
              syms[i], rawSym, modifiers, keyboard.virtualDevice() ? nullptr : keyboard.wlr()
          );
          if (result.has_value()) {
            matched = std::move(result);
            handled = true;
            break;
          }
          keyboard.consumed().erase(event->keycode);
        }
      }
      // A global shortcut comes after every compositor bind and modal; its press and release never reach a client.
      if (!handled
          && !confirmationConsumed
          && !captured
          && !modifierOnly
          && nsyms > 0
          && m_context.parts.globalShortcuts != nullptr) {
        handled = m_context.parts.globalShortcuts->press(
            reinterpret_cast<uintptr_t>(&keyboard), event->keycode, syms[0], rawSym, modifiers, event->time_msec
        );
      }
      if (matched.has_value()) {
        if (Overview* overview = m_context.parts.overview.get(); overview != nullptr && overview->interactive()) {
          overview->setFocusRing(Overview::FocusRing::Shown);
        }
        keyboard.armRepeat(*matched, event->keycode);
        if (std::optional<Keybind> release = m_context.keybinds.releasePhase(*matched)) {
          keyboard.holdRelease(event->keycode, std::move(*release));
        }
      }
      // Unbound plain keys drive overview navigation instead of reaching clients, unless a layer surface (launcher,
      // panel) holds the keyboard: its Escape/arrows belong to it, not to the filmstrip.
      if (!handled && seat->keyboard_state.focused_surface == nullptr) {
        Overview* overview = m_context.parts.overview.get();
        // Shift stays plain: it types capitals into the filter and turns Tab into a step back.
        const uint32_t plain = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2 | WLR_MODIFIER_SHIFT);
        if (overview != nullptr && overview->interactive() && (plain == 0 || plain == WLR_MODIFIER_CTRL)) {
          if (plain == WLR_MODIFIER_CTRL) {
            // Ctrl shortcuts follow the key, not the layout or Caps Lock, like keybinds do.
            const uint32_t key = rawSym != XKB_KEY_NoSymbol ? rawSym : nsyms > 0 ? syms[0] : XKB_KEY_NoSymbol;
            handled = overview->handleFallbackKey(xkb_keysym_to_lower(key), false, true);
          } else {
            for (int i = 0; i < nsyms && !handled; ++i) {
              handled = overview->handleFallbackKey(syms[i], (modifiers & WLR_MODIFIER_SHIFT) != 0);
            }
          }
        }
      }
      if (handled) {
        keyboard.consumed().insert(event->keycode);
      }
      if (vtSwitched) {
        // Every release lands on the other VT, so keeping the pressed-key
        // bookkeeping would swallow a later, unrelated release on this one.
        m_context.keyboards.forgetConsumedKeycodes();
      }
    } else if (event->state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      keyboard.endRepeat(event->keycode);
      keyEvent.context->tap = m_context.keybinds.releaseModifierTap(&keyboard, event->keycode);
      handled = keyboard.consumed().erase(event->keycode) > 0;
      keyboard.runReleaseBind(event->keycode);
    }

    return handled ? KeyResult::Consume : KeyResult::Pass;
  }

  KeyResult KeyDispatch::inputMethodStage(KeyEvent& event) {
    Keyboard& keyboard = *event.keyboard;
    wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab(keyboard);
    if (grab == nullptr) {
      return KeyResult::Pass;
    }
    // The client saw this key go down before the grab began: the release is its own, or the key repeats there.
    if (keyboard.clientKeys().erase(event.keycode) > 0 && event.state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      return KeyResult::Pass;
    }
    wlr_input_method_keyboard_grab_v2_set_keyboard(grab, keyboard.wlr());
    wlr_input_method_keyboard_grab_v2_send_key(
        grab, event.time_msec, event.keycode, static_cast<wl_keyboard_key_state>(event.state)
    );
    return KeyResult::Consume;
  }

  KeyResult KeyDispatch::focusedClientStage(KeyEvent& event) {
    Keyboard& keyboard = *event.keyboard;
    wlr_seat* seat = m_context.parts.seat->wlr();
    // Overview holds the seat, so windows see no keys until it closes. It never hands keyboard focus to a view
    // while open (focusView skips the seat enter), so a non-null focus here is a layer surface that took it
    // deliberately, e.g. a launcher panel; those keep typing.
    const Overview* overview = m_context.parts.overview.get();
    const bool overviewOwnsKeyboard =
        overview != nullptr && overview->active() && seat->keyboard_state.focused_surface == nullptr;
    if (event.state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      keyboard.clientKeys().erase(event.keycode);
    }
    if (!overviewOwnsKeyboard) {
      if (event.state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        keyboard.clientKeys().insert(event.keycode);
      }
      wlr_seat_set_keyboard(seat, keyboard.wlr());
      wlr_seat_keyboard_notify_key(
          seat, event.time_msec, event.keycode, static_cast<wl_keyboard_key_state>(event.state)
      );
      if (event.state == WL_KEYBOARD_KEY_STATE_PRESSED && seat->keyboard_state.focused_surface != nullptr) {
        if (View* focused = View::fromSurface(seat->keyboard_state.focused_surface); focused != nullptr) {
          focused->ping();
        }
      }
    }
    return KeyResult::Consume;
  }

  wlr_input_method_keyboard_grab_v2* KeyDispatch::activeInputMethodGrab(const Keyboard& keyboard) const {
    if (m_context.model.session.locked()) {
      return nullptr;
    }
    return m_context.parts.inputMethodRelay->grabForKeyboard(keyboard.wlr());
  }

} // namespace andromeda
