#include "input/keyboard.h"

#include "core/log.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "input/assist_keyboard.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/input_capture.h"
#include "input/input_settings.h"
#include "input/keybinds.h"
#include "input/keyboard_layout.h"
#include "input/keyboard_state.h"
#include "input/keyboards.h"
#include "input/large_text_reader.h"
#include "input/mac_edit_chord.h"
#include "input/screen_reader.h"
#include "input/seat.h"
#include "input/shortcut_keysym.h"
#include "input/text_input.h"
#include "model/overlay_port.h"
#include "overview/overview.h"
#include "overview/snap_assist.h"
#include "overview/snap_flyout.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "scene/quit_confirm.h"
#include "server/desktop_settings_manager.h"
#include "server/desktop_shell.h"
#include "server/global_shortcut_service.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <ctime>
#include <optional>
#include <utility>

namespace andromeda {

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

  Keyboard::Keyboard(const PolicyContext& context, wlr_input_device* device)
      : m_context(context), m_keyboard(wlr_keyboard_from_input_device(device)),
        m_virtual(
            wlr_input_device_get_virtual_keyboard(device) != nullptr
            || (context.parts.eisInput != nullptr && context.parts.eisInput->ownsDevice(device))
        ),
        m_deviceName(device->name != nullptr ? device->name : ""),
        m_repeatTimer(
            wl_event_loop_add_timer(wl_display_get_event_loop(context.model.device.display()), onRepeatTimer, this)
        ) {
    if (m_virtual) {
      m_context.parts.inputMethodRelay->canonicalizeOwnedKeyboardKeymap(m_keyboard);
    }
    applyConfig();
    m_modifiers.notify = onModifiers;
    wl_signal_add(&m_keyboard->events.modifiers, &m_modifiers);
    m_key.notify = onKey;
    wl_signal_add(&m_keyboard->events.key, &m_key);
    m_destroy.notify = onDestroy;
    wl_signal_add(&device->events.destroy, &m_destroy);
    m_pipeline.set(KeyStage::EditShortcuts, [this](KeyEvent& event) { return editShortcutStage(event); });
    m_pipeline.set(KeyStage::Bindings, [this](KeyEvent& event) { return bindingsStage(event); });
    m_pipeline.set(KeyStage::InputMethodGrab, [this](KeyEvent& event) { return inputMethodStage(event); });
    m_pipeline.set(KeyStage::FocusedClient, [this](KeyEvent& event) { return focusedClientStage(event); });
  }
  void Keyboard::applyConfig() {
    cancelRepeat();
    if (m_virtual) {
      return;
    }
    const InputSettings& input = inputSettings();
    const InputSettings::Device* device = input.findDevice(m_deviceName);

    const bool enabled = device != nullptr ? device->enabled.value_or(true) : true;
    libinput_device* libinputDevice =
        wlr_input_device_is_libinput(&m_keyboard->base) ? wlr_libinput_get_device_handle(&m_keyboard->base) : nullptr;
    // A device that is also a pointer, touch, or tablet device has one send-events mode, owned by that device's path.
    const bool sharedDevice = libinputDevice != nullptr
        && (libinput_device_has_capability(libinputDevice, LIBINPUT_DEVICE_CAP_POINTER) != 0
            || libinput_device_has_capability(libinputDevice, LIBINPUT_DEVICE_CAP_TOUCH) != 0
            || libinput_device_has_capability(libinputDevice, LIBINPUT_DEVICE_CAP_TABLET_TOOL) != 0
            || libinput_device_has_capability(libinputDevice, LIBINPUT_DEVICE_CAP_TABLET_PAD) != 0);
    if (libinputDevice != nullptr && !sharedDevice) {
      if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
        libinput_device_config_send_events_set_mode(
            libinputDevice, enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
        );
      } else if (!enabled) {
        kLog.warn("input: '{}' cannot be disabled", m_deviceName);
      }
    }

    const XkbNames names = resolveXkbNames(input.keyboard, device, m_context.keyboards.systemKeymap());
    const int repeatRate = device != nullptr && device->repeatRate ? *device->repeatRate : input.keyboard.repeatRate;
    const int repeatDelay =
        device != nullptr && device->repeatDelay ? *device->repeatDelay : input.keyboard.repeatDelay;
    xkb_keymap* keymap = m_context.keyboards.compileKeymap(names);
    if (keymap != nullptr) {
      // Restoring lock state emits a synthetic modifiers event. It must not
      // select an inactive keyboard as the user's current input source.
      m_syncingLayout = true;
      const bool applied = setKeyboardKeymapPreservingState(m_keyboard, keymap);
      m_syncingLayout = false;
      if (!applied) {
        wlr_log(WLR_ERROR, "failed to apply keyboard keymap");
      }
      xkb_keymap_unref(keymap);
    } else {
      wlr_log(WLR_ERROR, "failed to create keyboard keymap");
    }
    wlr_keyboard_set_repeat_info(m_keyboard, repeatRate, repeatDelay);
    // A changed keymap starts in group zero; an identical map keeps its state.
    // Record either without treating config reload as a user layout transition.
    m_lastNotifiedLayout = m_keyboard->xkb_state == nullptr
        ? XKB_LAYOUT_INVALID
        : xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
  }

  bool Keyboard::cycleLayout() {
    // A virtual keyboard's keymap belongs to its client, so its groups are not
    // ours to rotate. Same reason applyConfig leaves them alone.
    if (m_virtual || m_keyboard->keymap == nullptr || m_keyboard->xkb_state == nullptr) {
      return false;
    }
    const xkb_layout_index_t count = xkb_keymap_num_layouts(m_keyboard->keymap);
    if (count < 2) {
      return false;
    }
    const xkb_layout_index_t current = xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    const xkb_layout_index_t next = (current + 1) % count;
    // Locking the group through wlroots rather than xkbcommon directly is what gets the new group out to clients: it
    // refreshes wlr_keyboard::modifiers and emits the modifiers event the seat forwards.
    wlr_keyboard_notify_modifiers(
        m_keyboard, m_keyboard->modifiers.depressed, m_keyboard->modifiers.latched, m_keyboard->modifiers.locked, next
    );
    const xkb_layout_index_t effective = xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    const char* name = xkb_keymap_layout_get_name(m_keyboard->keymap, effective);
    kLog.info(
        "'{}' switched to layout {}/{} ({})", m_deviceName, effective + 1, count, name != nullptr ? name : "unnamed"
    );
    return effective == next;
  }

  void Keyboard::syncLayoutFrom(const Keyboard& source) {
    if (m_virtual
        || m_keyboard->keymap == nullptr
        || m_keyboard->xkb_state == nullptr
        || source.m_virtual
        || source.m_keyboard->keymap == nullptr
        || source.m_keyboard->xkb_state == nullptr) {
      return;
    }
    const xkb_layout_index_t sourceGroup =
        xkb_state_serialize_layout(source.m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    const std::optional<xkb_layout_index_t> targetGroup =
        matchingLayoutGroup(m_keyboard->keymap, source.m_keyboard->keymap, sourceGroup);
    if (targetGroup.has_value()) {
      setLayout(*targetGroup);
    }
  }

  bool Keyboard::setLayoutByName(std::string_view name) {
    if (m_virtual || m_keyboard->keymap == nullptr || m_keyboard->xkb_state == nullptr) {
      return false;
    }
    const std::optional<xkb_layout_index_t> group = layoutGroupNamed(m_keyboard->keymap, name);
    if (!group.has_value()) {
      return false;
    }
    setLayout(*group);
    return true;
  }

  void Keyboard::setLayout(xkb_layout_index_t group) {
    if (m_virtual
        || m_keyboard->keymap == nullptr
        || m_keyboard->xkb_state == nullptr
        || group >= xkb_keymap_num_layouts(m_keyboard->keymap)
        || xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE) == group) {
      return;
    }
    // wlroots emits the modifiers signal synchronously. Keep this synthetic
    // update away from the seat and input-method paths, which must continue to
    // describe the keyboard that produced the real input event.
    m_syncingLayout = true;
    wlr_keyboard_notify_modifiers(
        m_keyboard, m_keyboard->modifiers.depressed, m_keyboard->modifiers.latched, m_keyboard->modifiers.locked, group
    );
    m_syncingLayout = false;
    m_lastNotifiedLayout = xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
  }

  void Keyboard::notifyLayoutIfChanged() {
    if (m_virtual || m_keyboard->keymap == nullptr || m_keyboard->xkb_state == nullptr) {
      return;
    }
    const xkb_layout_index_t effective = xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    if (effective == m_lastNotifiedLayout) {
      return;
    }
    m_lastNotifiedLayout = effective;
    m_context.keyboards.layoutChanged(this);
  }

  void Keyboard::withholdKey(uint32_t keycode, bool pressed) {
    if (pressed) {
      m_consumedKeycodes.insert(keycode);
    } else {
      m_consumedKeycodes.erase(keycode);
    }
  }

  void Keyboard::adoptKeymap(const Keyboard& source) {
    wlr_keyboard* from = source.m_keyboard;
    if (from->keymap == nullptr) {
      return;
    }
    const bool keymapChanged = m_keyboard->keymap != from->keymap;
    const auto previousGroup = m_keyboard->xkb_state == nullptr
        ? XKB_LAYOUT_INVALID
        : xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    m_syncingLayout = true;
    const bool applied = setKeyboardKeymapPreservingState(m_keyboard, from->keymap);
    m_syncingLayout = false;
    if (!applied) {
      wlr_log(WLR_ERROR, "failed to apply keyboard keymap");
      return;
    }
    wlr_keyboard_set_repeat_info(m_keyboard, from->repeat_info.rate, from->repeat_info.delay);
    syncLayoutFrom(source);
    const auto currentGroup = m_keyboard->xkb_state == nullptr
        ? XKB_LAYOUT_INVALID
        : xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    // A synthetic keyboard may be the selected layout source or fallback.
    if (!m_virtual && (keymapChanged || previousGroup != currentGroup)) {
      m_context.requests.keyboardLayoutChanged();
    }
  }

  wlr_input_method_keyboard_grab_v2* Keyboard::activeInputMethodGrab() const {
    if (m_context.model.session.locked()) {
      return nullptr;
    }
    return m_context.parts.inputMethodRelay->grabForKeyboard(m_keyboard);
  }

  Keyboard::~Keyboard() {
    if (m_repeatTimer != nullptr) {
      wl_event_source_remove(m_repeatTimer);
      m_repeatTimer = nullptr;
    }
    if (m_modifiers.link.next != nullptr) {
      wl_list_remove(&m_modifiers.link);
      wl_list_remove(&m_key.link);
      wl_list_remove(&m_destroy.link);
    }
  }

  void Keyboard::onModifiers(wl_listener* listener, void* /*data*/) {
    Keyboard* self;
    self = wl_container_of(listener, self, m_modifiers);
    self->handleModifiers();
  }

  void Keyboard::onKey(wl_listener* listener, void* data) {
    Keyboard* self;
    self = wl_container_of(listener, self, m_key);
    self->handleKey(data);
  }

  void Keyboard::onDestroy(wl_listener* listener, void* /*data*/) {
    Keyboard* self;
    self = wl_container_of(listener, self, m_destroy);
    self->handleDestroy();
  }

  void Keyboard::prepareInputCapture(bool ending) {
    cancelRepeat();
    // The capture client receives the releases, so held release actions end now.
    endReleaseBinds();
    if (ending) {
      for (size_t index = 0; index < m_keyboard->num_keycodes; ++index) {
        m_consumedKeycodes.insert(m_keyboard->keycodes[index]);
      }
      return;
    }
    if (wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab(); grab != nullptr) {
      for (size_t index = 0; index < m_keyboard->num_keycodes; ++index) {
        const uint32_t keycode = m_keyboard->keycodes[index];
        if (!m_consumedKeycodes.contains(keycode)) {
          wlr_input_method_keyboard_grab_v2_send_key(grab, 0, keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
        }
      }
      wlr_keyboard_modifiers neutral{};
      wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &neutral);
    }
  }

  void Keyboard::handleModifiers() {
    // A client gets the pointer's move before the key that came after it.
    m_context.parts.cursor->flushMotion();
    if (InputCapture* capture = m_context.parts.inputCapture.get();
        capture != nullptr && (capture->capabilities() & 1U) != 0) {
      if (!m_syncingLayout && !m_context.keyboards.syncingLocks() && !m_virtual) {
        m_context.keyboards.rememberInputSource(*this);
      }
      if (!m_virtual) {
        capture->captureModifiers(m_keyboard);
      }
      return;
    }
    wlr_seat* seat = m_context.parts.seat->wlr();
    if (m_syncingLayout || m_context.keyboards.syncingLocks()) {
      m_context.keyboards.refreshLeds();
      // A config reload can remap the seat's current keyboard to a differently
      // ordered matching group. Forward that current state, but never select or
      // forward a sibling keyboard merely because it was synchronized.
      if (wlr_seat_get_keyboard(seat) == m_keyboard) {
        wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab();
        if (grab != nullptr) {
          wlr_input_method_keyboard_grab_v2_set_keyboard(grab, m_keyboard);
          wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &m_keyboard->modifiers);
        } else {
          wlr_seat_keyboard_notify_modifiers(seat, &m_keyboard->modifiers);
        }
        m_context.parts.seat->notifyPointerModifiers();
      }
      return;
    }
    if (!m_virtual && m_context.parts.eisInput != nullptr) {
      m_context.parts.eisInput->updateModifiers(m_keyboard->modifiers);
    }
    m_context.keyboards.rememberInputSource(*this);
    cancelRepeat();
    m_context.requests.notifyIdleActivity();
    wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab();
    if (grab != nullptr) {
      wlr_input_method_keyboard_grab_v2_set_keyboard(grab, m_keyboard);
      wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &m_keyboard->modifiers);
    } else {
      wlr_seat_set_keyboard(seat, m_keyboard);
      wlr_seat_keyboard_notify_modifiers(seat, &m_keyboard->modifiers);
    }
    // A grabbed keyboard may differ from the seat keyboard. Only forward
    // masks belonging to the keymap already sent to pointer clients.
    if (wlr_seat_get_keyboard(seat) == m_keyboard) {
      m_context.parts.seat->notifyPointerModifiers();
    }
    m_context.parts.cursor->refreshInteractiveCursor();
    notifyLayoutIfChanged();
    // Virtual keyboards (paste, input methods, remote input) hold no lock state of their own.
    if (DesktopShell* shell = m_context.parts.desktopShell.get(); shell != nullptr && !m_virtual) {
      shell->setLockKeys(
          xkb_state_led_name_is_active(m_keyboard->xkb_state, XKB_LED_NAME_CAPS) > 0,
          xkb_state_led_name_is_active(m_keyboard->xkb_state, XKB_LED_NAME_NUM) > 0,
          xkb_state_led_name_is_active(m_keyboard->xkb_state, XKB_LED_NAME_SCROLL) > 0
      );
    }
  }

  void Keyboard::handleKey(void* data) {
    auto* event = static_cast<wlr_keyboard_key_event*>(data);
    m_context.parts.cursor->flushMotion();
    // Virtual keyboards are never filtered; what the filter lets through comes back on its own keyboard.
    if (AssistKeyboard* assist = m_context.parts.assistKeyboard.get();
        assist != nullptr && !m_virtual && !AssistKeyboard::owns(m_keyboard) && assist->filter(*this, *event)) {
      return;
    }
    // Every key the seat is given, also one a binding takes; an input method only mirrors them.
    if (LargeTextReader* largeText = m_context.parts.largeText.get();
        largeText != nullptr && !m_context.parts.inputMethodRelay->ownsKeyboard(m_keyboard)) {
      largeText->key(*this, *event);
    }
    // Before any path that returns early, so a held global shortcut always ends. The press is in
    // m_consumedKeycodes, which keeps this release from the client on every path.
    if (GlobalShortcutService* shortcuts = m_context.parts.globalShortcuts.get();
        shortcuts != nullptr && event->state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      shortcuts->release(reinterpret_cast<uintptr_t>(this), event->keycode, event->time_msec);
    }
    if (InputCapture* capture = m_context.parts.inputCapture.get();
        capture != nullptr && (capture->capabilities() & 1U) != 0 && m_virtual) {
      if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        m_consumedKeycodes.insert(event->keycode);
      } else {
        m_consumedKeycodes.erase(event->keycode);
      }
      return;
    }
    m_context.keyboards.rememberInputSource(*this);
    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
      m_context.requests.notifyInputActivity();
    } else {
      m_context.requests.notifyIdleActivity();
    }

    uint32_t keycode = event->keycode + 8;
    const xkb_keysym_t* syms = nullptr;
    int nsyms = xkb_state_key_get_syms(m_keyboard->xkb_state, keycode, &syms);
    xkb_keymap* keymap = xkb_state_get_keymap(m_keyboard->xkb_state);
    const xkb_layout_index_t layout = xkb_state_key_get_layout(m_keyboard->xkb_state, keycode);
    const uint32_t rawSym = rawShortcutKeysym(keymap, keycode, layout);
    const bool modifierOnly = nsyms > 0 && syms[0] >= XKB_KEY_Shift_L && syms[0] <= XKB_KEY_Hyper_R;

    // An XF86 key can arrive from a dedicated hotkey device while its modifiers are held on the main keyboard. Match
    // against the combined seat-wide state so those chords behave like keys on one device.
    uint32_t modifiers = m_context.keyboards.modifiers(true);
    if (QuitConfirm* confirm = m_context.parts.quitConfirm.get();
        confirm != nullptr && confirm->visible() && m_virtual && !confirm->acceptsVirtualKeyboard()) {
      if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        m_consumedKeycodes.insert(event->keycode);
      } else {
        m_consumedKeycodes.erase(event->keycode);
      }
      return;
    }
    if (InputCapture* capture = m_context.parts.inputCapture.get(); capture != nullptr && capture->active()) {
      cancelRepeat();
      const bool pressed = event->state == WL_KEYBOARD_KEY_STATE_PRESSED;
      if (!m_virtual && pressed) {
        const bool escape =
            (modifiers & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)) == (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)
            && std::ranges::any_of(std::span(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0), [](xkb_keysym_t sym) {
                 return sym == XKB_KEY_Escape;
               });
        bool vt = false;
        for (int index = 0; index < nsyms && !escape; ++index) {
          vt = m_context.keybinds.handleVtSwitch(syms[index], modifiers) || vt;
        }
        if (escape || vt) {
          capture->suspend();
          m_consumedKeycodes.insert(event->keycode);
          return;
        }
      }
      if ((capture->capabilities() & 1U) != 0) {
        if (pressed) {
          m_consumedKeycodes.insert(event->keycode);
        } else {
          m_consumedKeycodes.erase(event->keycode);
        }
        if (!m_virtual) {
          capture->captureKey(event->time_msec, m_keyboard, event->keycode, pressed);
        }
        return;
      }
    }
    // A password typed right after the lock request must not land in the window that still has the focus. Releases go
    // on, so no key stays held there.
    if (m_context.requests.lockPending() && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
      cancelRepeat();
      m_consumedKeycodes.insert(event->keycode);
      return;
    }
    // The screen reader comes before bindings and apps. The ways out of a reader that hangs are never its to take.
    if (ScreenReader* reader = m_context.parts.screenReader.get(); reader != nullptr && !m_virtual) {
      const std::span<const xkb_keysym_t> keys(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0);
      const bool reserved = std::ranges::any_of(keys, [&](xkb_keysym_t sym) {
        const Keybind* bind = m_context.keybinds.matchKeybind(sym, rawSym, modifiers);
        return Keybinds::vtSwitchTarget(sym, modifiers) != 0
            || (bind != nullptr && bind->action == KeybindAction::ScreenReaderToggle);
      });
      const bool pressed = event->state == WL_KEYBOARD_KEY_STATE_PRESSED;
      if (reader->key(*this, *event, modifiers, reserved)) {
        if (pressed) {
          cancelRepeat();
          m_context.keybinds.cancelModifierTap();
          m_consumedKeycodes.insert(event->keycode);
        } else {
          m_consumedKeycodes.erase(event->keycode);
        }
        return;
      }
    }
    KeyEvent keyEvent{.time_msec = event->time_msec, .keycode = event->keycode, .state = event->state};
    const KeyContext context{
        .syms = syms, .nsyms = nsyms, .rawSym = rawSym, .modifierOnly = modifierOnly, .modifiers = modifiers
    };
    m_keyContext = &context;
    m_pipeline.run(keyEvent);
    m_keyContext = nullptr;
    // A modifier-only action runs after its release reaches the focused
    // client, so opening a surface cannot strand the old focus with Mod held.
    if (m_modifierTap.has_value()) {
      const Keybind tap = *std::exchange(m_modifierTap, std::nullopt);
      m_context.keybinds.executeKeybindAction(tap, KeybindSource::Input);
    }
  }

  std::optional<uint32_t> Keyboard::injectKeysym(xkb_keysym_t keysym, uint32_t state) {
    xkb_keymap* keymap = m_keyboard->keymap;
    if (keymap == nullptr || inputCaptureOwnsKeyboard()) {
      return std::nullopt;
    }
    const std::optional<TypedKey> key = keyForKeysym(
        keymap, xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE), keysym
    );
    if (!key) {
      return std::nullopt;
    }
    // The client derives the keysym from the modifiers it last received, so a key above the base level needs its
    // level's modifiers around it.
    if (key->mods == 0) {
      injectKeycode(key->keycode, state);
      return key->keycode;
    }
    wlr_keyboard_modifiers shifted = m_keyboard->modifiers;
    shifted.depressed |= key->mods;
    sendSeatModifiers(shifted);
    injectKeycode(key->keycode, state);
    sendSeatModifiers(m_keyboard->modifiers);
    return key->keycode;
  }

  void Keyboard::typeText(std::string_view text) {
    m_context.parts.cursor->flushMotion();
    wlr_seat* seat = m_context.parts.seat->wlr();
    wlr_surface* focused = seat->keyboard_state.focused_surface;
    if (m_keyboard->keymap == nullptr || focused == nullptr || inputCaptureOwnsKeyboard()) {
      kLog.debug("insert_text dropped: no window to type into, or the keyboard is captured");
      return;
    }
    // An X11 client looks a key up in whatever keymap the X server holds by then, and Xwayland applies the keymap that
    // follows the text before it processes the keys: a temporary keymap types wrong characters there.
    const bool x11 = wlr_xwayland_surface_try_from_wlr_surface(focused) != nullptr;
    const TypingPlan plan = planTyping(
        m_keyboard->keymap, xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE), text, !x11
    );
    if (!plan.dropped.empty()) {
      kLog.debug(
          "insert_text dropped {} characters: {}", plan.dropped.size(),
          x11 ? "not in the keymap, which an X11 window needs" : "no key types them"
      );
    }
    m_context.requests.notifyInputActivity();
    wlr_seat_set_keyboard(seat, m_keyboard);
    for (const TypedRun& run : plan.runs) {
      typeRun(run);
    }
    // What the user holds or has locked, as before the text.
    wlr_seat_keyboard_notify_modifiers(seat, &m_keyboard->modifiers);
    m_context.requests.notifyIdleActivity();
    if (View* view = View::fromSurface(focused); view != nullptr) {
      view->ping();
    }
  }

  // Straight to the focused client, with only the modifiers each key's level needs: finished text never passes a bind
  // or the input method.
  void Keyboard::typeRun(const TypedRun& run) {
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
    xkb_layout_index_t layout = xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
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
      sendKeymap(*m_keyboard);
    }
  }

  bool Keyboard::inputCaptureOwnsKeyboard() const {
    const InputCapture* capture = m_context.parts.inputCapture.get();
    return capture != nullptr && (capture->active() || (capture->capabilities() & 1U) != 0);
  }

  void Keyboard::injectKeycode(uint32_t keycode, uint32_t state) {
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
    };
    m_pipeline.runAfterBindings(event);
    // The key event above goes first, as for a physical key; then the seat modifier state follows a modifier key.
    const xkb_keysym_t* syms = nullptr;
    const int nsyms = xkb_state_key_get_syms(m_keyboard->xkb_state, keycode + 8, &syms);
    if (nsyms > 0 && syms[0] >= XKB_KEY_Shift_L && syms[0] <= XKB_KEY_Hyper_R) {
      xkb_state* xkb = m_keyboard->xkb_state;
      xkb_state_update_key(xkb, keycode + 8, state == WL_KEYBOARD_KEY_STATE_PRESSED ? XKB_KEY_DOWN : XKB_KEY_UP);
      wlr_keyboard_notify_modifiers(
          m_keyboard,
          xkb_state_serialize_mods(xkb, XKB_STATE_MODS_DEPRESSED),
          xkb_state_serialize_mods(xkb, XKB_STATE_MODS_LATCHED),
          xkb_state_serialize_mods(xkb, XKB_STATE_MODS_LOCKED),
          xkb_state_serialize_layout(xkb, XKB_STATE_LAYOUT_LOCKED)
      );
    }
  }

  void Keyboard::sendSeatModifiers(wlr_keyboard_modifiers modifiers) {
    if (wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab(); grab != nullptr) {
      wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &modifiers);
    } else {
      wlr_seat_keyboard_notify_modifiers(m_context.parts.seat->wlr(), &modifiers);
    }
  }

  KeyResult Keyboard::editShortcutStage(KeyEvent& event) {
    if (event.state != WL_KEYBOARD_KEY_STATE_PRESSED
        || !inputSettings().macEditShortcuts
        || m_keyContext->modifierOnly
        || m_context.keybinds.keyboardShortcutsInhibited()) {
      return KeyResult::Pass;
    }
    // A recorded chord, a modal confirmation and the snap pickers take their keys in the bindings stage.
    const DesktopSettingsManager* recorder = m_context.parts.desktopSettings.get();
    const QuitConfirm* confirm = m_context.parts.quitConfirm.get();
    const SnapFlyout* flyout = m_context.parts.snapFlyout.get();
    const SnapAssist* assist = m_context.parts.snapAssist.get();
    if ((recorder != nullptr && recorder->capturingChord()) || (confirm != nullptr && confirm->visible())
        || (flyout != nullptr && flyout->active()) || (assist != nullptr && assist->active())) {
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
    const uint32_t modifiers = m_keyContext->modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    const std::optional<uint32_t> chord =
        macEditChordModifiers(m_keyContext->rawSym, modifiers, isTerminalAppId(appId != nullptr ? appId : ""));
    if (!chord.has_value()) {
      return KeyResult::Pass;
    }
    // Super alone opens the launcher on release; this chord used it.
    m_context.keybinds.cancelModifierTap();
    cancelRepeat();
    // A tap with the chord's modifiers, then the real state again: the window never repeats the key, and a Super
    // released before the key cannot leave Ctrl held.
    xkb_keymap* keymap = m_keyboard->keymap;
    xkb_mod_mask_t depressed = 1U << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_CTRL);
    if ((*chord & WLR_MODIFIER_SHIFT) != 0) {
      depressed |= 1U << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_SHIFT);
    }
    wlr_keyboard_modifiers sent = m_keyboard->modifiers;
    sent.depressed = depressed;
    sent.latched = 0;
    wlr_seat_set_keyboard(seat, m_keyboard);
    wlr_seat_keyboard_notify_modifiers(seat, &sent);
    wlr_seat_keyboard_notify_key(seat, event.time_msec, event.keycode, WL_KEYBOARD_KEY_STATE_PRESSED);
    wlr_seat_keyboard_notify_key(seat, event.time_msec, event.keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
    wlr_seat_keyboard_notify_modifiers(seat, &m_keyboard->modifiers);
    view->ping();
    // The bindings stage drops the physical release.
    m_consumedKeycodes.insert(event.keycode);
    return KeyResult::Consume;
  }

  KeyResult Keyboard::bindingsStage(KeyEvent& keyEvent) {
    const KeyEvent* event = &keyEvent;
    const KeyContext& ctx = *m_keyContext;
    const xkb_keysym_t* syms = ctx.syms;
    const int nsyms = ctx.nsyms;
    const uint32_t rawSym = ctx.rawSym;
    const bool modifierOnly = ctx.modifierOnly;
    const uint32_t modifiers = ctx.modifiers;
    wlr_seat* seat = m_context.parts.seat->wlr();
    bool handled = false;
    std::optional<Keybind>& modifierTap = m_modifierTap;
    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
      if (!modifierOnly && nsyms > 0) {
        m_context.parts.cursor->noteTyping();
      }
      // IME echoes must not cancel the original key's pending tap. While Settings records a chord, a lone modifier
      // is part of that chord and must not arm its own bind.
      const DesktopSettingsManager* recorder = m_context.parts.desktopSettings.get();
      if (recorder != nullptr && recorder->capturingChord()) {
        m_context.keybinds.cancelModifierTap();
      } else if (!m_context.parts.inputMethodRelay->ownsKeyboard(m_keyboard)) {
        m_context.keybinds.armModifierTap(
            this, event->keycode, std::span<const uint32_t>(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0), modifiers
        );
      }
      cancelRepeat();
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
            if (!m_virtual && confirm->canRemember() && (syms[i] == XKB_KEY_r || syms[i] == XKB_KEY_R)) {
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
          if (confirmed) {
            if (confirm->kind() == QuitConfirm::Kind::SessionQuit) {
              m_context.requests.requestSessionExit();
            } else if (confirm->kind() == QuitConfirm::Kind::InputEmulation) {
              m_context.requests.confirmInputEmulation();
            } else if (confirm->kind() == QuitConfirm::Kind::InputCapture
                       || confirm->kind() == QuitConfirm::Kind::RemoteInput) {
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
      // The Snap Layouts flyout holds the keyboard while open: arrows, Enter and Escape drive it, any other key closes it
      // and goes on to binds and clients.
      // A key that is a bind (Super+Left, Alt+Tab) goes to the bind: the flyout and assist step aside for it.
      if (!modifierOnly && nsyms > 0 && m_context.keybinds.matchKeybind(syms[0], rawSym, modifiers) != nullptr) {
        m_context.model.ports.overlay->dismissSnapChrome();
      }
      if (!confirmationConsumed && !modifierOnly && nsyms > 0 && !m_context.model.session.locked()) {
        if (SnapFlyout* flyout = m_context.parts.snapFlyout.get();
            flyout != nullptr && flyout->active() && flyout->key(syms[0])) {
          m_consumedKeycodes.insert(event->keycode);
          handled = true;
          confirmationConsumed = true;
        } else if (
            SnapAssist* assist = m_context.parts.snapAssist.get();
            assist != nullptr && assist->active() && assist->key(syms[0])
        ) {
          m_consumedKeycodes.insert(event->keycode);
          handled = true;
          confirmationConsumed = true;
        }
      }
      // Escape ends a dictation and goes no further; with Ctrl, Alt or Super it is a shortcut of its own.
      if (InputMethodRelay* relay = m_context.parts.inputMethodRelay.get(); !confirmationConsumed
          && relay->dictating()
          && (modifiers & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO)) == 0
          && !relay->ownsKeyboard(m_keyboard)
          && std::ranges::contains(std::span(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0), XKB_KEY_Escape)) {
        relay->endDictation();
        handled = true;
        confirmationConsumed = true;
      }
      // Escape calls off a drag. The apps cannot: a drag keeps every key from them. Ctrl, Shift and Alt pick what a drop
      // does, so they may be held.
      if (!confirmationConsumed && (modifiers & WLR_MODIFIER_LOGO) == 0
          && std::ranges::contains(std::span(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0), XKB_KEY_Escape)) {
        // The end of a drag can hand the keyboard to a window, whose enter must not list this key as held.
        m_consumedKeycodes.insert(event->keycode);
        if (m_context.parts.seat->cancelPointerDrag()) {
          handled = true;
          confirmationConsumed = true;
        } else {
          m_consumedKeycodes.erase(event->keycode);
        }
      }
      // A settings app recording a chord takes the press before any bind can fire on it.
      bool captured = false;
      if (!confirmationConsumed && !modifierOnly && nsyms > 0 && !m_context.model.session.locked()) {
        if (DesktopSettingsManager* settings = m_context.parts.desktopSettings.get();
            settings != nullptr && settings->capturingChord()) {
          m_consumedKeycodes.insert(event->keycode);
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
          m_consumedKeycodes.insert(event->keycode);
          std::optional<Keybind> result = m_context.keybinds.handleKeybind(syms[i], rawSym, modifiers, *this);
          if (result.has_value()) {
            matched = std::move(result);
            handled = true;
            break;
          }
          m_consumedKeycodes.erase(event->keycode);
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
            reinterpret_cast<uintptr_t>(this), event->keycode, syms[0], rawSym, modifiers, event->time_msec
        );
      }
      if (matched.has_value()) {
        if (Overview* overview = m_context.parts.overview.get(); overview != nullptr && overview->interactive()) {
          overview->setFocusRing(Overview::FocusRing::Shown);
        }
        armRepeat(*matched, event->keycode);
        if (std::optional<Keybind> release = m_context.keybinds.releasePhase(*matched)) {
          m_releaseBinds.insert_or_assign(event->keycode, std::move(*release));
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
        m_consumedKeycodes.insert(event->keycode);
      }
      if (vtSwitched) {
        // Every release lands on the other VT, so keeping the pressed-key
        // bookkeeping would swallow a later, unrelated release on this one.
        m_context.keyboards.forgetConsumedKeycodes();
      }
    } else if (event->state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      if (m_repeat.has_value() && event->keycode == m_repeat->keycode) {
        cancelRepeat();
      }
      modifierTap = m_context.keybinds.releaseModifierTap(this, event->keycode);
      handled = m_consumedKeycodes.erase(event->keycode) > 0;
      runReleaseBind(event->keycode);
    }

    return handled ? KeyResult::Consume : KeyResult::Pass;
  }

  KeyResult Keyboard::inputMethodStage(KeyEvent& event) {
    wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab();
    if (grab == nullptr) {
      return KeyResult::Pass;
    }
    // The client saw this key go down before the grab began: the release is its own, or the key repeats there.
    if (m_clientKeycodes.erase(event.keycode) > 0 && event.state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      return KeyResult::Pass;
    }
    wlr_input_method_keyboard_grab_v2_set_keyboard(grab, m_keyboard);
    wlr_input_method_keyboard_grab_v2_send_key(
        grab, event.time_msec, event.keycode, static_cast<wl_keyboard_key_state>(event.state)
    );
    return KeyResult::Consume;
  }

  KeyResult Keyboard::focusedClientStage(KeyEvent& event) {
    wlr_seat* seat = m_context.parts.seat->wlr();
    // Overview holds the seat, so windows see no keys until it closes. It never hands keyboard focus to a view
    // while open (focusView skips the seat enter), so a non-null focus here is a layer surface that took it
    // deliberately, e.g. a launcher panel; those keep typing.
    const Overview* overview = m_context.parts.overview.get();
    const bool overviewOwnsKeyboard =
        overview != nullptr && overview->active() && seat->keyboard_state.focused_surface == nullptr;
    if (event.state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      m_clientKeycodes.erase(event.keycode);
    }
    if (!overviewOwnsKeyboard) {
      if (event.state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        m_clientKeycodes.insert(event.keycode);
      }
      wlr_seat_set_keyboard(seat, m_keyboard);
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

  void Keyboard::handleDestroy() {
    cancelRepeat();
    wl_list_remove(&m_modifiers.link);
    wl_list_remove(&m_key.link);
    wl_list_remove(&m_destroy.link);
    m_modifiers.link.next = nullptr;
    m_key.link.next = nullptr;
    m_destroy.link.next = nullptr;
    m_context.keybinds.cancelModifierTap();
    // An unplugged device never sends the release: end each held action now.
    endReleaseBinds();
    if (ScreenReader* reader = m_context.parts.screenReader.get()) {
      reader->forget(*this);
    }
    m_context.keyboards.remove(this);
  }

  void Keyboard::forgetConsumedKeycodes() {
    m_consumedKeycodes.clear();
    // A repeating bind would run on in an inactive session: its release goes elsewhere.
    cancelRepeat();
    // A power-key hold must not shut down after its release went to another VT.
    endReleaseBinds();
  }

  void Keyboard::endReleaseBinds() {
    while (!m_releaseBinds.empty()) {
      runReleaseBind(m_releaseBinds.begin()->first);
    }
  }

  void Keyboard::runReleaseBind(uint32_t keycode) {
    const auto it = m_releaseBinds.find(keycode);
    if (it == m_releaseBinds.end()) {
      return;
    }
    const Keybind bind = std::move(it->second);
    m_releaseBinds.erase(it);
    m_context.keybinds.runReleasePhase(bind);
  }

  void Keyboard::armRepeat(const Keybind& bind, uint32_t keycode) {
    const int32_t rate = m_keyboard->repeat_info.rate;
    const int32_t delay = m_keyboard->repeat_info.delay;
    const bool repeatable = bind.action != KeybindAction::ScratchpadToggle
        && bind.action != KeybindAction::ScratchpadFocusNext
        && bind.action != KeybindAction::ScratchpadWindowShowNext
        && bind.action != KeybindAction::ScratchpadWindowShowPrevious;
    if (!bind.repeat || !repeatable || rate <= 0 || delay <= 0 || m_repeatTimer == nullptr) {
      cancelRepeat();
      return;
    }
    m_repeat = KeyRepeat{.bind = bind, .keycode = keycode, .intervalMs = std::max(1, 1000 / rate)};
    wl_event_source_timer_update(m_repeatTimer, delay);
  }

  void Keyboard::cancelRepeat() {
    if (m_repeat.has_value()) {
      m_repeat.reset();
      wl_event_source_timer_update(m_repeatTimer, 0);
    }
  }

  int Keyboard::onRepeatTimer(void* data) {
    auto* self = static_cast<Keyboard*>(data);
    if (!self->m_repeat.has_value()) {
      return 0;
    }
    const KeyRepeat repeat = *self->m_repeat;
    if (self->m_context.model.session.locked() && !repeat.bind.allowWhenLocked) {
      self->cancelRepeat();
      return 0;
    }
    if (self->m_context.keybinds.keyboardShortcutsInhibited() && !repeat.bind.allowWhenInhibited) {
      self->cancelRepeat();
      return 0;
    }
    self->m_context.requests.notifyIdleActivity();
    self->m_context.keybinds.executeKeybindAction(repeat.bind, KeybindSource::Input);
    // The action may have cancelled the repeat (a lock, a config reload).
    if (self->m_repeat.has_value()) {
      wl_event_source_timer_update(self->m_repeatTimer, repeat.intervalMs);
    }
    return 0;
  }

} // namespace andromeda
