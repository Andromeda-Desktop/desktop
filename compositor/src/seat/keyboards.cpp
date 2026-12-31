#include "seat/keyboards.h"

#include "core/log.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "model/focus_port.h"
#include "policy/eis_part.h"
#include "policy/input_capture_part.h"
#include "policy/large_text_part.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "policy/server_requests.h"
#include "policy/text_input_part.h"
#include "policy/xwayland_part.h"
#include "qos/controller.h"
#include "qos/holds.h"
#include "seat/caps_lock.h"
#include "seat/global_shortcut_service.h"
#include "seat/keyboard.h"
#include "seat/keyboard_layout.h"
#include "seat/keyboard_leds.h"
#include "seat/system_keymap.h"
#include "settings/input_settings.h"
#include "util/main_loop_worker.h"
#include "util/surface_client.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <unordered_set>
#include <utility>

namespace andromeda {
  namespace {
    constexpr Logger kLog("keyboard");
  } // namespace

  Keyboards::Keyboards(const PolicyContext& context) : m_context(context) {}

  Keyboards::~Keyboards() { xkb_keymap_unref(m_compiledKeymap); }

  void Keyboards::configure(Keyboard& keyboard) {
    xkb_keymap* keymap = nullptr;
    if (!keyboard.virtualDevice()) {
      const InputSettings& input = inputSettings();
      keymap = compileKeymap(resolveXkbNames(input.keyboard, input.findDevice(keyboard.deviceName()), m_systemKeymap));
    }
    keyboard.applyConfig(keymap);
    xkb_keymap_unref(keymap);
  }

  void Keyboards::add(wlr_input_device* device) {
    const PolicyAbove& above = m_context.above;
    const bool seatHasKeyboard = above.seat->keyboard() != nullptr;
    const bool virtualDevice = wlr_input_device_get_virtual_keyboard(device) != nullptr
        || (above.eisInput != nullptr && above.eisInput->ownsDevice(device));
    auto added = std::make_unique<Keyboard>(m_context, device, virtualDevice);
    if (virtualDevice) {
      above.inputMethodRelay->canonicalizeOwnedKeyboardKeymap(added->wlr());
    }
    configure(*added);
    added->start();
    m_keyboards.push_back(std::move(added));
    Keyboard* keyboard = m_keyboards.back().get();

    if (!keyboard->virtualDevice()) {
      if (m_layoutSource == nullptr) {
        m_layoutSource = keyboard;
        // Locked since the start, before any keyboard was there.
        if (m_context.model.session.locked()) {
          usePasswordLayout();
        }
      } else {
        keyboard->syncLayoutFrom(*m_layoutSource);
      }
      m_context.requests.keyboardLayoutChanged();
    }

    // Pending virtual keyboards are promoted only after their first keymap.
    // Keep the same guard for physical-keymap setup failures so wlroots never
    // broadcasts a transient no-keymap event from this path.
    if (!seatHasKeyboard && keyboard->wlr()->keymap != nullptr) {
      above.seat->setKeyboard(keyboard->wlr());
    }
    m_leds->add(keyboard->wlr(), keyboard->virtualDevice(), inputSettings().keyboard.numlockToggle);
    if (above.inputCapture != nullptr && !keyboard->virtualDevice()) {
      above.inputCapture->addKeyboard(keyboard->wlr());
    }
  }

  void Keyboards::remove(Keyboard* keyboard) {
    const PolicyAbove& above = m_context.above;
    const bool seatKeyboardRemoved = above.seat->keyboard() == keyboard->wlr();
    const bool sourceRemoved = m_layoutSource == keyboard;
    const bool layoutKeyboardRemoved = !keyboard->virtualDevice();
    if (m_inputSource == keyboard) {
      m_inputSource = nullptr;
    }
    if (m_leds != nullptr) {
      m_leds->remove(keyboard->wlr());
    }
    std::erase_if(m_keyboards, [keyboard](const std::unique_ptr<Keyboard>& entry) { return entry.get() == keyboard; });
    if (seatKeyboardRemoved) {
      wlr_keyboard* replacement = m_inputSource != nullptr ? m_inputSource->wlr() : nullptr;
      if (replacement == nullptr) {
        for (const auto& entry : m_keyboards) {
          if (entry->wlr()->keymap != nullptr) {
            replacement = entry->wlr();
            break;
          }
        }
      }
      // Detach wlroots' later destroy listener so it cannot clear the replacement.
      above.seat->setKeyboard(replacement);
      // Publish the replacement keymap before its masks, or neutralize the
      // pointer-only client once the last keyboard is gone.
      above.seat->notifyPointerModifiers(replacement == nullptr);
    }
    if (sourceRemoved) {
      m_layoutSource = nullptr;
      for (const auto& entry : m_keyboards) {
        if (!entry->virtualDevice()) {
          m_layoutSource = entry.get();
          break;
        }
      }
    }
    // A fallback keyboard can provide the layout even when the canonical source is unusable.
    if (sourceRemoved || layoutKeyboardRemoved) {
      m_context.requests.keyboardLayoutChanged();
    }
    m_context.requests.updateSeatCapabilities();
  }

  void Keyboards::clear() {
    m_keyboards.clear();
    m_layoutSource = nullptr;
    m_inputSource = nullptr;
  }

  void Keyboards::startLeds() {
    m_leds = std::make_unique<KeyboardLeds>(
        wl_display_get_event_loop(m_context.model.device.display()), [this](wlr_keyboard* keyboard) {
          const auto& relay = m_context.above.inputMethodRelay;
          return relay == nullptr || !relay->ownsKeyboard(keyboard);
        }
    );
  }

  void Keyboards::stopLeds() { m_leds.reset(); }

  void Keyboards::refreshLeds() {
    if (!m_context.model.session.stopping() && m_leds != nullptr) {
      m_leds->update();
    }
  }

  bool Keyboards::syncingLocks() const { return m_leds != nullptr && m_leds->syncing(); }

  uint32_t Keyboards::modifiers(bool includeCaptured) const {
    const PolicyAbove& above = m_context.above;
    if (!includeCaptured && above.inputCapture != nullptr && (above.inputCapture->capabilities() & 1U) != 0) {
      return 0;
    }
    uint32_t modifiers = 0;
    for (const auto& keyboard : m_keyboards) {
      if (keyboard == nullptr
          || keyboard->wlr() == nullptr
          || (above.inputMethodRelay != nullptr && above.inputMethodRelay->ownsKeyboard(keyboard->wlr()))) {
        continue;
      }
      // Input-method-owned virtual keyboards mirror events that already ran
      // through shortcut matching. Their last mask can also outlive the grab,
      // so folding it back in can turn a later plain key into a stale chord.
      modifiers |= wlr_keyboard_get_modifiers(keyboard->wlr());
    }
    return modifiers;
  }

  bool Keyboards::keyConsumed(wlr_keyboard* keyboard, uint32_t keycode) const {
    const auto entry =
        std::ranges::find_if(m_keyboards, [keyboard](const auto& candidate) { return candidate->wlr() == keyboard; });
    return entry != m_keyboards.end() && (*entry)->consumed().contains(keycode);
  }

  void Keyboards::forgetConsumedKeycodes() {
    for (const std::unique_ptr<Keyboard>& entry : m_keyboards) {
      entry->forgetConsumedKeycodes();
      if (m_context.parts.globalShortcuts != nullptr) {
        m_context.parts.globalShortcuts->removeKeyboard(reinterpret_cast<uintptr_t>(entry.get()));
      }
    }
  }

  void Keyboards::rememberInputSource(Keyboard& keyboard) {
    const auto& relay = m_context.above.inputMethodRelay;
    if (relay == nullptr || !relay->ownsKeyboard(keyboard.wlr())) {
      m_inputSource = &keyboard;
    }
    if (!m_context.model.session.stopping() && m_leds != nullptr) {
      m_leds->update(keyboard.wlr());
    }
  }

  Keyboard* Keyboards::synthetic() const {
    if (m_inputSource != nullptr) {
      return m_inputSource;
    }
    return m_keyboards.empty() ? nullptr : m_keyboards.front().get();
  }

  std::optional<KeyboardLayoutState> Keyboards::layoutState() const {
    const Keyboard* source = m_layoutSource;
    auto usable = [](const Keyboard* keyboard) {
      return keyboard != nullptr
          && !keyboard->virtualDevice()
          && keyboard->wlr()->keymap != nullptr
          && keyboard->wlr()->xkb_state != nullptr;
    };
    if (!usable(source)) {
      source = nullptr;
      for (const auto& keyboard : m_keyboards) {
        if (usable(keyboard.get())) {
          source = keyboard.get();
          break;
        }
      }
    }
    if (source == nullptr) {
      return std::nullopt;
    }

    wlr_keyboard* wlrKeyboard = source->wlr();
    KeyboardLayoutState state;
    state.keymap = wlrKeyboard->keymap;
    const xkb_layout_index_t count = xkb_keymap_num_layouts(wlrKeyboard->keymap);
    state.names.reserve(count);
    for (xkb_layout_index_t i = 0; i < count; ++i) {
      const char* name = xkb_keymap_layout_get_name(wlrKeyboard->keymap, i);
      state.names.emplace_back(name != nullptr ? name : "");
    }
    state.currentIndex = xkb_state_serialize_layout(wlrKeyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    return state;
  }

  bool Keyboards::cycleLayout() {
    if (m_layoutSource != nullptr && m_layoutSource->cycleLayout()) {
      return true;
    }
    for (const auto& keyboard : m_keyboards) {
      if (keyboard.get() != m_layoutSource && keyboard->cycleLayout()) {
        return true;
      }
    }
    return false;
  }

  bool Keyboards::setLayout(std::string_view layout) {
    if (layout.empty()) {
      return false;
    }
    Keyboard* source = nullptr;
    if (m_layoutSource != nullptr && m_layoutSource->setLayoutByName(layout)) {
      source = m_layoutSource;
    } else {
      for (const auto& keyboard : m_keyboards) {
        if (keyboard.get() != m_layoutSource && keyboard->setLayoutByName(layout)) {
          source = keyboard.get();
          break;
        }
      }
    }
    if (source == nullptr) {
      return false;
    }
    layoutChanged(source);
    return true;
  }

  void Keyboards::layoutChanged(Keyboard* origin) {
    m_layoutSource = origin;
    syncLayout(origin);
    m_context.requests.keyboardLayoutChanged();
  }

  void Keyboards::syncLayout(Keyboard* source) {
    for (const auto& keyboard : m_keyboards) {
      if (keyboard.get() != source) {
        keyboard->syncLayoutFrom(*source);
      }
    }
  }

  void Keyboards::usePasswordLayout() {
    const auto state = layoutState();
    if (!state.has_value()) {
      return;
    }
    const xkb_layout_index_t group = passwordLayoutGroup(state->keymap, state->currentIndex);
    if (group != state->currentIndex && setLayout(state->names[group]) && m_layoutBeforeLock.empty()) {
      m_layoutBeforeLock = state->names[state->currentIndex];
    }
  }

  void Keyboards::restoreLayoutAfterLock() {
    if (!m_layoutBeforeLock.empty()) {
      setLayout(std::exchange(m_layoutBeforeLock, {}));
    }
  }

  xkb_keymap* Keyboards::compileKeymap(const XkbNames& names) {
    if (m_compiledKeymap == nullptr || names != m_compiledKeymapNames) {
      xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
      if (context == nullptr) {
        return nullptr;
      }
      const xkb_rule_names rules{
          .rules = nullptr,
          .model = names.model.empty() ? nullptr : names.model.c_str(),
          .layout = names.layout.empty() ? nullptr : names.layout.c_str(),
          .variant = names.variant.empty() ? nullptr : names.variant.c_str(),
          .options = names.options.empty() ? nullptr : names.options.c_str(),
      };
      xkb_keymap* keymap = xkb_keymap_new_from_names(context, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS);
      xkb_context_unref(context);
      if (keymap == nullptr) {
        return nullptr;
      }
      xkb_keymap_unref(m_compiledKeymap);
      m_compiledKeymap = releaseCapsLockOnPress(keymap);
      m_compiledKeymapNames = names;
    }
    return xkb_keymap_ref(m_compiledKeymap);
  }

  void Keyboards::refreshSystemKeymap() {
    if (!usesSystemXkbNames(inputSettings())) {
      if (adoptSystemKeymap({})) {
        reloadKeymaps();
      }
      return;
    }
    if (m_keymapWorker == nullptr) {
      m_keymapWorker =
          std::make_unique<MainLoopWorker>(wl_display_get_event_loop(m_context.model.device.display()), "andro-keymap");
      m_keymapQuery = std::make_unique<SystemKeymapQuery>(wl_display_get_event_loop(m_context.model.device.display()));
    }
    m_keymapQuery->query([this](XkbNames names) {
      m_keymapWorker->post<XkbNames>(
          [names = std::move(names)]() mutable { return validSystemKeymap(std::move(names)); },
          [this](XkbNames valid) {
            // A later reload may have turned the system keymap off while the read ran.
            if (usesSystemXkbNames(inputSettings()) && adoptSystemKeymap(std::move(valid))) {
              reloadKeymaps();
            }
          }
      );
    });
  }

  bool Keyboards::adoptSystemKeymap(XkbNames names) {
    if (names == m_systemKeymap) {
      return false;
    }
    if (!names.empty()) {
      kLog.info(
          "using the systemd-localed keymap: layout='{}' variant='{}' options='{}' model='{}'", names.layout,
          names.variant, names.options, names.model
      );
    }
    m_systemKeymap = std::move(names);
    return true;
  }

  void Keyboards::stopSystemKeymap() {
    m_keymapWorker.reset();
    m_keymapQuery.reset();
  }

  void Keyboards::reloadKeymaps() {
    const PolicyAbove& above = m_context.above;
    // A reload reads the XKB files again.
    xkb_keymap_unref(m_compiledKeymap);
    m_compiledKeymap = nullptr;
    m_surfaceLayouts.clear();
    above.seat->applyKeymap();
    for (const auto& keyboard : m_keyboards) {
      configure(*keyboard);
      if (above.inputCapture != nullptr && !keyboard->virtualDevice()) {
        above.inputCapture->updateKeymap(keyboard->wlr());
      }
      // A rebuilt keymap can gain locks absent from its predecessor. Reapply
      // shared state after the per-device restoration has finished.
      refreshLeds();
    }
    if (above.eisInput != nullptr) {
      above.eisInput->applyConfig();
    }
    if (m_layoutSource != nullptr) {
      syncLayout(m_layoutSource);
      m_context.requests.keyboardLayoutChanged();
    }
  }

  void Keyboards::enter(wlr_surface* surface, KeyboardGrab grab) {
    const PolicyParts& parts = m_context.parts;
    const PolicyAbove& above = m_context.above;
    if (above.inputCapture != nullptr && (above.inputCapture->capabilities() & 1U) != 0) {
      return;
    }
    // An enter tells the held modifiers, and with them which letters of a password are capitals.
    if (m_context.requests.desktopCovered()) {
      setWaiting(surface, grab);
      return;
    }
    dropWaiting();
    wlr_seat* seat = above.seat->wlr();
    wlr_surface* previous = seat->keyboard_state.focused_surface;
    const bool leavesXwayland = above.xwayland != nullptr
        && previous != nullptr
        && wlr_xwayland_surface_try_from_wlr_surface(previous) != nullptr
        && surface != nullptr
        && wlr_xwayland_surface_try_from_wlr_surface(surface) == nullptr;

    if (inputSettings().keyboard.trackLayout == TrackLayout::Window) {
      if (const auto state = layoutState();
          state.has_value() && state->currentIndex < state->names.size() && !state->names.empty()) {
        const std::string_view current = state->names[state->currentIndex];
        if (!current.empty()) {
          m_surfaceLayouts.remember(seat->keyboard_state.focused_surface, current);
          if (surface != nullptr) {
            const std::optional<std::string_view> recalled = m_surfaceLayouts.recall(surface);
            const std::string_view first =
                state->names[m_context.model.session.locked() ? passwordLayoutGroup(state->keymap, 0) : 0];
            const std::string_view target = recalled.value_or(first);
            if (!target.empty() && target != current) {
              // Drop focus before changing the group so the outgoing client
              // cannot receive the incoming surface's modifier state.
              wlr_seat_keyboard_notify_clear_focus(seat);
              if (!setLayout(target) && recalled.has_value()) {
                m_surfaceLayouts.forget(surface);
                setLayout(state->names.front());
              }
            }
          }
        }
      }
    }

    if (surface != nullptr) {
      View* focusedView = View::fromSurface(wlr_surface_get_root_surface(surface));
      if (focusedView != nullptr) {
        qos::registry().focusedPid = focusedView->pid();
      }
      if (parts.qos != nullptr) {
        parts.qos->focus(focusedView != nullptr ? focusedView->pid() : surfaceClientPid(surface));
      }
    }

    // An active grab's enter handler decides where focus goes; an xdg_popup grab ignores it entirely.
    const auto enterSeat =
        [seat,
         grab](wlr_surface* target, const uint32_t* keycodes, size_t count, const wlr_keyboard_modifiers* modifiers) {
          if (grab == KeyboardGrab::Bypass) {
            wlr_seat_keyboard_enter(seat, target, keycodes, count, modifiers);
          } else {
            wlr_seat_keyboard_notify_enter(seat, target, keycodes, count, modifiers);
          }
        };

    wlr_keyboard* keyboard = wlr_seat_get_keyboard(seat);
    if (keyboard == nullptr) {
      enterSeat(surface, nullptr, 0, nullptr);
      if (leavesXwayland) {
        above.xwayland->scheduleFocusClear();
      }
      return;
    }

    // The device's key array is physical state. Keys a bind consumed never
    // reached a client and their release never will, so handing them over as
    // held keys strands them: XWayland turns that into an endless key repeat.
    const std::unordered_set<uint32_t>* consumed = nullptr;
    for (const std::unique_ptr<Keyboard>& entry : m_keyboards) {
      if (entry->wlr() == keyboard) {
        consumed = &entry->consumed();
        break;
      }
    }
    if (consumed == nullptr || consumed->empty()) {
      enterSeat(surface, keyboard->keycodes, keyboard->num_keycodes, &keyboard->modifiers);
      if (leavesXwayland) {
        above.xwayland->scheduleFocusClear();
      }
      return;
    }
    std::array<uint32_t, WLR_KEYBOARD_KEYS_CAP> forwarded{};
    size_t count = 0;
    for (size_t i = 0; i < keyboard->num_keycodes; ++i) {
      if (!consumed->contains(keyboard->keycodes[i])) {
        forwarded[count++] = keyboard->keycodes[i];
      }
    }
    enterSeat(surface, forwarded.data(), count, &keyboard->modifiers);
    if (leavesXwayland) {
      above.xwayland->scheduleFocusClear();
    }
  }

  void Keyboards::setWaiting(wlr_surface* surface, KeyboardGrab grab) {
    dropWaiting();
    if (surface == nullptr) {
      return;
    }
    m_waiting.surface = surface;
    m_waiting.grab = grab;
    m_waiting.unmap.connect(&surface->events.unmap, [this](void*) { dropWaiting(); });
    m_waiting.destroy.connect(&surface->events.destroy, [this](void*) { dropWaiting(); });
  }

  void Keyboards::dropWaiting() {
    m_waiting.surface = nullptr;
    m_waiting.unmap.disconnect();
    m_waiting.destroy.disconnect();
  }

  bool Keyboards::enterWaiting() {
    wlr_surface* surface = m_waiting.surface;
    if (surface == nullptr || !surface->mapped) {
      return false;
    }
    enter(surface, m_waiting.grab);
    return true;
  }

  void Keyboards::clearFocus() {
    dropWaiting();
    wlr_seat* seat = m_context.above.seat->wlr();
    // Remember what the outgoing surface was using, but leave the active layout
    // alone because no incoming surface has a layout to restore.
    if (inputSettings().keyboard.trackLayout == TrackLayout::Window) {
      if (const auto state = layoutState(); state.has_value() && state->currentIndex < state->names.size()) {
        m_surfaceLayouts.remember(seat->keyboard_state.focused_surface, state->names[state->currentIndex]);
      }
    }
    wlr_seat_keyboard_notify_clear_focus(seat);
  }

} // namespace andromeda
