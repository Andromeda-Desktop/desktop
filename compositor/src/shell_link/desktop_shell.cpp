#include "shell_link/desktop_shell.h"

#include "assist/hover_clicker.h"
#include "assist/keyboard_lift.h"
#include "assist/magnifier.h"
#include "assist/text_input.h"
#include "chrome/shell_notice.h"
#include "config/store.h"
#include "core/log.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "desktop-unstable-v1-protocol.h"
#include "model/activity_port.h"
#include "output/output.h"
#include "output/screens.h"
#include "policy/key_entry.h"
#include "policy/large_text_part.h"
#include "policy/overview_part.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "policy/server_requests.h"
#include "protocols/action_trail.h"
#include "seat/global_shortcut_service.h"
#include "seat/keybinds.h"
#include "seat/keyboard.h"
#include "seat/keyboards.h"
#include "shell_link/area_scroller.h"
#include "shell_link/clipboard_gate.h"
#include "shell_link/still_capture.h"
#include "view/view.h"
#include "view/windows.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <utility>
#include <wayland-server-protocol.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

namespace andromeda {

  namespace {

    constexpr Logger kLog("desktop-shell");
    constexpr uint32_t kVersion = 21;
    constexpr size_t kMaxAppActivity = 256;
    constexpr size_t kMaxDictationBytes = 4000;

    // The lock screen's process is the same binary and stays bound when the shell is gone.
    bool isLockProcess(const wl_client* client) {
      pid_t pid = 0;
      wl_client_get_credentials(client, &pid, nullptr, nullptr);
      std::ifstream file(std::format("/proc/{}/cmdline", pid), std::ios::binary);
      std::string program;
      std::string command;
      std::getline(file, program, '\0');
      std::getline(file, command, '\0');
      return command == "lock";
    }

    static_assert(static_cast<uint32_t>(DictationState::Off) == DSK_SHELL_V1_DICTATION_OFF);
    static_assert(static_cast<uint32_t>(DictationState::Ready) == DSK_SHELL_V1_DICTATION_READY);
    static_assert(static_cast<uint32_t>(DictationState::NoField) == DSK_SHELL_V1_DICTATION_NO_FIELD);
    static_assert(static_cast<uint32_t>(DictationState::Protected) == DSK_SHELL_V1_DICTATION_PROTECTED);
    static_assert(static_cast<uint32_t>(DictationState::Composing) == DSK_SHELL_V1_DICTATION_COMPOSING);
    static_assert(static_cast<uint32_t>(DictationState::KeysOnly) == DSK_SHELL_V1_DICTATION_KEYS_ONLY);

    bool dictationTextFits(const char* text) {
      if (std::string_view(text).size() <= kMaxDictationBytes) {
        return true;
      }
      kLog.warn("dictated text dropped: more than {} bytes", kMaxDictationBytes);
      return false;
    }

    bool matchesUtilityRole(const View& view, UtilityShortcutRole role) {
      if (role != UtilityShortcutRole::Wallpaper) {
        return true;
      }
      const char* appId = view.appId();
      return appId != nullptr && std::string_view(appId) == "dev.andromeda.Wallpaper";
    }

    // A selector popup takes a grab; a tooltip does not.
    bool hasGrabbingPopup(const View& view) {
      wlr_xdg_popup* popup = nullptr;
      wl_list_for_each(popup, &view.toplevel()->base->popups, link) {
        if (popup->seat != nullptr && popup->base->surface->mapped) {
          return true;
        }
      }
      return false;
    }

    DesktopShell* shellFrom(wl_resource* resource) {
      return static_cast<DesktopShell*>(wl_resource_get_user_data(resource));
    }

    std::uint64_t monotonicMs() {
      return static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
              .count()
      );
    }

  } // namespace

  DesktopShell::DesktopShell(const PolicyContext& context)
      : m_context(context), m_areaScroller(std::make_unique<AreaScroller>(context)),
        m_clipboardGate(
            std::make_unique<ClipboardGate>(
                wl_display_get_event_loop(context.model.device.display()),
                ClipboardAsk::Shell{
                    .ask = [this](uint32_t serial, const std::string& app) { return sendClipboardBlocked(serial, app); },
                    .end = [this](uint32_t serial) { sendClipboardBlockedEnd(serial); },
                }
            )
        ) {
    m_global = wl_global_create(context.model.device.display(), &dsk_shell_v1_interface, kVersion, this, bind);
  }

  DesktopShell::~DesktopShell() {
    for (wl_resource* resource : m_resources) {
      wl_resource_set_user_data(resource, nullptr);
    }
    if (m_global != nullptr) {
      wl_global_destroy(m_global);
    }
  }

  void DesktopShell::bind(wl_client* client, void* data, uint32_t version, uint32_t id) {
    auto* self = static_cast<DesktopShell*>(data);
    wl_resource* resource = wl_resource_create(client, &dsk_shell_v1_interface, static_cast<int>(version), id);
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, &kImplementation, self, handleResourceDestroyed);
    self->m_resources.push_back(resource);
    if (self->m_context.requests.isSessionShell(client) && !isLockProcess(client)) {
      self->m_sessionShells.push_back(resource);
      if (ShellNotice* notice = self->m_context.parts.shellNotice.get(); notice != nullptr) {
        notice->shellBound();
      }
    }
    self->sendLockKeys(resource);
    self->sendTextInputState(resource);
    self->sendAccessibilityState(resource);
    self->sendHoverClickState(resource);
    self->sendZoomFollow(resource);
    // A shell that binds after a restart into the lock (Server::enterRestartLock) still must start its lock screen.
    if (self->m_relocked && version >= DSK_SHELL_V1_RELOCK_SINCE_VERSION) {
      dsk_shell_v1_send_relock(resource);
    }
    if (self->m_restartPending && version >= DSK_SHELL_V1_RESTARTED_SINCE_VERSION) {
      self->m_restartPending = false;
      dsk_shell_v1_send_restarted(resource);
    }
    self->m_context.requests.showConfigDiagnostics();
    if (configStore().plain()) {
      (void)self->sendAction("plain-start on", KeybindSource::Program);
    }
  }

  void DesktopShell::handleDestroy(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }

  void DesktopShell::handleResourceDestroyed(wl_resource* resource) {
    if (DesktopShell* self = shellFrom(resource)) {
      std::erase(self->m_resources, resource);
      if (std::erase(self->m_sessionShells, resource) > 0
          && self->m_sessionShells.empty()
          && !self->m_context.model.session.stopping()) {
        self->m_clipboardGate->drop();
        if (ShellNotice* notice = self->m_context.parts.shellNotice.get(); notice != nullptr) {
          notice->shellMissing();
        }
      }
      self->m_grants.drop(resource);
      for (auto* registration : {&self->m_settings, &self->m_activity, &self->m_wallpaper}) {
        if (registration->owner == resource) {
          *registration = {};
          self->cancelUtilityShortcut();
        }
      }
      if (self->m_freezeOwner == resource) {
        self->m_freezeOwner = nullptr;
      }
      if (self->m_peekOwner == resource) {
        self->endPeek();
      }
      if (self->m_dictationOwner == resource) {
        self->m_dictationOwner = nullptr;
        if (InputMethodRelay* relay = self->m_context.parts.inputMethodRelay.get(); relay != nullptr) {
          relay->endDictation();
        }
      }
      if (self->m_hoverPanelOwner == resource) {
        self->m_hoverPanelOwner = nullptr;
        if (HoverClicker* hover = self->m_context.parts.hoverClicker.get(); hover != nullptr) {
          hover->shellGone();
        }
      }
      if (self->m_textInputFollower == resource) {
        handleFollowTextInput(nullptr, resource, 0);
      }
      if (self->m_tapOwner == resource) {
        self->m_tapOwner = nullptr;
        if (InputMethodRelay* relay = self->m_context.parts.inputMethodRelay.get(); relay != nullptr) {
          relay->setTapContacts(DSK_SHELL_V1_TEXT_INPUT_TAP_TOUCH);
        }
      }
      if (self->m_keyboardOwner == resource) {
        handleSetOnScreenKeyboard(nullptr, resource, nullptr, 0, 0, 0, 0);
      }
      if (self->m_keyboardRoomOwner == resource) {
        handleSetOnScreenKeyboardRoom(nullptr, resource, 0);
      }
      if (std::erase_if(self->m_appActivity, [resource](const auto& entry) { return entry.second.owner == resource; })
          != 0) {
        self->m_context.model.ports.activity->scheduleQos();
      }
      self->releaseKeys();
    }
  }

  bool DesktopShell::sendDragLocation(uint32_t id, const char* output, bool right, uint32_t kinds, wl_client* source) {
    bool sent = false;
    for (wl_resource* resource : m_resources) {
      auto* client = wl_resource_get_client(resource);
      if (wl_resource_get_version(resource) >= DSK_SHELL_V1_DRAG_LOCATION_SINCE_VERSION
          && m_context.requests.isSessionShell(client)) {
        dsk_shell_v1_send_drag_location(resource, id, output, right, kinds, source == client);
        sent = true;
      }
    }
    return sent;
  }

  void DesktopShell::sendDragEnded(uint32_t id, bool dropped, bool alt, wl_client* source) {
    for (wl_resource* resource : m_resources) {
      auto* client = wl_resource_get_client(resource);
      if (wl_resource_get_version(resource) >= DSK_SHELL_V1_DRAG_ENDED_SINCE_VERSION
          && m_context.requests.isSessionShell(client)) {
        dsk_shell_v1_send_drag_ended(resource, id, dropped, alt && source == client);
      }
    }
  }

  bool DesktopShell::sendAction(std::string_view command, KeybindSource source) {
    if (source == KeybindSource::SeatPress) {
      if (command == "settings-open" && offerUtilityShortcut(UtilityShortcutRole::Settings)) {
        return true;
      }
      if (command == "activity-open" && offerUtilityShortcut(UtilityShortcutRole::Activity)) {
        return true;
      }
      if (command == "panel-open wallpaper" && offerUtilityShortcut(UtilityShortcutRole::Wallpaper)) {
        return true;
      }
    }
    const std::string line(command);
    const std::string name = trail::commandName(command);
    const bool logged = m_actionRepeats.pass(name, trail::kHeldKey);
    for (wl_resource* resource : m_resources) {
      // The shell logs the same id with what it does.
      std::uint32_t id = 0;
      if (source != KeybindSource::Program
          && wl_resource_get_version(resource) >= DSK_SHELL_V1_USER_ACTION_SINCE_VERSION) {
        id = m_grants.issue(resource, monotonicMs());
      }
      if (logged) {
        kLog.info("to the shell: {}{}", name, id != 0 ? std::format(" id={}", id) : "");
      }
      if (id != 0) {
        dsk_shell_v1_send_user_action(resource, line.c_str(), id);
      } else {
        dsk_shell_v1_send_action(resource, line.c_str());
      }
    }
    return !m_resources.empty();
  }

  bool DesktopShell::showWindowMenu(const View& view, double lx, double ly) {
    const char* id = view.extForeignIdentifier();
    const Output* output = m_context.model.screens.at(lx, ly);
    if (id == nullptr || output == nullptr || view.attached()) {
      return false;
    }
    const wlr_box box = output->layoutBox();
    return sendAction(
        std::format("window-menu {} {} {:.0f} {:.0f}", id, output->wlr()->name, lx - box.x, ly - box.y),
        KeybindSource::Program
    );
  }

  bool DesktopShell::sendBell(std::string_view appId) {
    const std::string id(appId);
    bool sent = false;
    for (wl_resource* resource : m_resources) {
      if (wl_resource_get_version(resource) >= DSK_SHELL_V1_BELL_SINCE_VERSION) {
        dsk_shell_v1_send_bell(resource, id.c_str());
        sent = true;
      }
    }
    return sent;
  }

  void DesktopShell::setLockKeys(bool capsLock, bool numLock, bool scrollLock) {
    if (capsLock == m_capsLock && numLock == m_numLock && scrollLock == m_scrollLock) {
      return;
    }
    m_capsLock = capsLock;
    m_numLock = numLock;
    m_scrollLock = scrollLock;
    for (wl_resource* resource : m_resources) {
      sendLockKeys(resource);
    }
  }

  void DesktopShell::setAccessibility(const KeyAssistSettings& settings, uint32_t latched, uint32_t locked) {
    const auto bit = [](bool on, dsk_shell_v1_accessibility_feature feature) {
      return on ? static_cast<uint32_t>(feature) : 0U;
    };
    const AccessibilityState next{
        .features = bit(settings.stickyKeys, DSK_SHELL_V1_ACCESSIBILITY_FEATURE_STICKY_KEYS)
            | bit(settings.slowKeys, DSK_SHELL_V1_ACCESSIBILITY_FEATURE_SLOW_KEYS)
            | bit(settings.bounceKeys, DSK_SHELL_V1_ACCESSIBILITY_FEATURE_BOUNCE_KEYS)
            | bit(settings.mouseKeys, DSK_SHELL_V1_ACCESSIBILITY_FEATURE_MOUSE_KEYS),
        .latched = latched,
        .locked = locked,
    };
    if (next == m_accessibility) {
      return;
    }
    m_accessibility = next;
    for (wl_resource* resource : m_resources) {
      sendAccessibilityState(resource);
    }
  }

  void DesktopShell::sendAccessibilityState(wl_resource* resource) const {
    if (wl_resource_get_version(resource) >= DSK_SHELL_V1_ACCESSIBILITY_STATE_SINCE_VERSION) {
      dsk_shell_v1_send_accessibility_state(
          resource, m_accessibility.features, m_accessibility.latched, m_accessibility.locked
      );
    }
  }

  void DesktopShell::sendAccessibilityToggled(AssistFeature feature, bool enabled) {
    uint32_t bit = 0;
    switch (feature) {
    case AssistFeature::StickyKeys:
      bit = DSK_SHELL_V1_ACCESSIBILITY_FEATURE_STICKY_KEYS;
      break;
    case AssistFeature::SlowKeys:
      bit = DSK_SHELL_V1_ACCESSIBILITY_FEATURE_SLOW_KEYS;
      break;
    }
    for (wl_resource* resource : m_resources) {
      if (wl_resource_get_version(resource) >= DSK_SHELL_V1_ACCESSIBILITY_TOGGLED_SINCE_VERSION) {
        dsk_shell_v1_send_accessibility_toggled(resource, bit, enabled ? 1 : 0);
      }
    }
  }

  void DesktopShell::setHoverClick(bool enabled, HoverChoice choice, bool sticky, bool paused) {
    const HoverClickState next{.enabled = enabled, .choice = choice, .sticky = sticky, .paused = paused};
    if (next == m_hoverClick) {
      return;
    }
    m_hoverClick = next;
    for (wl_resource* resource : m_resources) {
      sendHoverClickState(resource);
    }
  }

  void DesktopShell::sendHoverClickState(wl_resource* resource) const {
    if (wl_resource_get_version(resource) < DSK_SHELL_V1_HOVER_CLICK_STATE_SINCE_VERSION) {
      return;
    }
    uint32_t action = DSK_SHELL_V1_HOVER_CLICK_CHOICE_LEFT;
    switch (m_hoverClick.choice) {
    case HoverChoice::Left:
      break;
    case HoverChoice::Right:
      action = DSK_SHELL_V1_HOVER_CLICK_CHOICE_RIGHT;
      break;
    case HoverChoice::Double:
      action = DSK_SHELL_V1_HOVER_CLICK_CHOICE_DOUBLE;
      break;
    case HoverChoice::Drag:
      action = DSK_SHELL_V1_HOVER_CLICK_CHOICE_DRAG;
      break;
    }
    dsk_shell_v1_send_hover_click_state(
        resource, m_hoverClick.enabled ? 1 : 0, action, m_hoverClick.sticky ? 1 : 0, m_hoverClick.paused ? 1 : 0
    );
  }

  void DesktopShell::handlePickHoverClick(wl_client* /*client*/, wl_resource* resource, uint32_t choice) {
    if (choice > DSK_SHELL_V1_HOVER_CLICK_CHOICE_PAUSE) {
      wl_resource_post_error(resource, DSK_SHELL_V1_ERROR_INVALID_HOVER_CLICK_CHOICE, "invalid choice %u", choice);
      return;
    }
    DesktopShell* self = shellFrom(resource);
    HoverClicker* hover = self != nullptr ? self->m_context.parts.hoverClicker.get() : nullptr;
    if (hover == nullptr) {
      return;
    }
    switch (static_cast<dsk_shell_v1_hover_click_choice>(choice)) {
    case DSK_SHELL_V1_HOVER_CLICK_CHOICE_LEFT:
      hover->choose(HoverChoice::Left);
      break;
    case DSK_SHELL_V1_HOVER_CLICK_CHOICE_RIGHT:
      hover->choose(HoverChoice::Right);
      break;
    case DSK_SHELL_V1_HOVER_CLICK_CHOICE_DOUBLE:
      hover->choose(HoverChoice::Double);
      break;
    case DSK_SHELL_V1_HOVER_CLICK_CHOICE_DRAG:
      hover->choose(HoverChoice::Drag);
      break;
    case DSK_SHELL_V1_HOVER_CLICK_CHOICE_PAUSE:
      hover->togglePause();
      break;
    }
  }

  void DesktopShell::handleSetHoverClickPanel(wl_client* /*client*/, wl_resource* resource, wl_resource* surface) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr) {
      return;
    }
    self->m_hoverPanelOwner = resource;
    if (HoverClicker* hover = self->m_context.parts.hoverClicker.get(); hover != nullptr) {
      hover->setPanel(surface != nullptr ? wlr_surface_from_resource(surface) : nullptr);
    }
  }

  void DesktopShell::setZoomFollow(bool caret, bool focus) {
    uint32_t sources = 0;
    if (caret) {
      sources |= DSK_SHELL_V1_ZOOM_SOURCE_CARET;
    }
    if (focus) {
      sources |= DSK_SHELL_V1_ZOOM_SOURCE_FOCUS;
    }
    if (sources == m_zoomFollow) {
      return;
    }
    m_zoomFollow = sources;
    for (wl_resource* resource : m_resources) {
      sendZoomFollow(resource);
    }
  }

  void DesktopShell::sendZoomFollow(wl_resource* resource) const {
    if (wl_resource_get_version(resource) >= DSK_SHELL_V1_ZOOM_FOLLOW_SINCE_VERSION) {
      dsk_shell_v1_send_zoom_follow(resource, m_zoomFollow);
    }
  }

  void DesktopShell::handleZoomRect(
      wl_client* client, wl_resource* resource, uint32_t source, int32_t x, int32_t y, int32_t width, int32_t height
  ) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr || !self->m_context.requests.isSessionShell(client) || (self->m_zoomFollow & source) == 0) {
      return;
    }
    const ZoomTarget target = source == DSK_SHELL_V1_ZOOM_SOURCE_CARET ? ZoomTarget::Caret : ZoomTarget::Focus;
    self->m_context.parts.magnifier->reported(target, {.x = x, .y = y, .width = width, .height = height});
  }

  void DesktopShell::setTextInputState(
      bool enabled, uint32_t purpose, uint32_t hint, int x, int y, int width, int height
  ) {
    const TextInputState state{enabled, purpose, hint, x, y, width, height};
    if (state == m_textInput) {
      return;
    }
    m_textInput = state;
    for (wl_resource* resource : m_resources) {
      sendTextInputState(resource);
    }
  }

  void DesktopShell::sendTextInputState(wl_resource* resource) const {
    if (wl_resource_get_version(resource) < DSK_SHELL_V1_TEXT_INPUT_STATE_SINCE_VERSION) {
      return;
    }
    dsk_shell_v1_send_text_input_state(
        resource,
        m_textInput.enabled ? 1 : 0,
        m_textInput.purpose,
        m_textInput.hint,
        m_textInput.x,
        m_textInput.y,
        m_textInput.width,
        m_textInput.height
    );
  }

  void DesktopShell::sendTextInputTapped() {
    for (wl_resource* resource : m_resources) {
      if (wl_resource_get_version(resource) >= DSK_SHELL_V1_TEXT_INPUT_TAPPED_SINCE_VERSION) {
        dsk_shell_v1_send_text_input_tapped(resource);
      }
    }
  }

  void DesktopShell::sendRelock() {
    if (std::exchange(m_relocked, true)) {
      return;
    }
    for (wl_resource* resource : m_resources) {
      if (wl_resource_get_version(resource) >= DSK_SHELL_V1_RELOCK_SINCE_VERSION) {
        dsk_shell_v1_send_relock(resource);
      }
    }
  }

  void DesktopShell::sendRecovered() {
    if (!std::exchange(m_relocked, false)) {
      return;
    }
    for (wl_resource* resource : m_resources) {
      if (wl_resource_get_version(resource) >= DSK_SHELL_V1_RECOVERED_SINCE_VERSION) {
        dsk_shell_v1_send_recovered(resource);
      }
    }
  }

  std::optional<uint32_t> DesktopShell::appActivity(uint32_t pid) const {
    const auto it = m_appActivity.find(pid);
    return it == m_appActivity.end() ? std::nullopt : std::optional<uint32_t>(it->second.flags);
  }

  static_assert(DesktopShell::kActivityAudio == DSK_SHELL_V1_APP_ACTIVITY_FLAG_AUDIO);
  static_assert(DesktopShell::kActivityCall == DSK_SHELL_V1_APP_ACTIVITY_FLAG_CALL);
  static_assert(DesktopShell::kActivityUserWork == DSK_SHELL_V1_APP_ACTIVITY_FLAG_USER_WORK);
  static_assert(DesktopShell::kActivityTrayItem == DSK_SHELL_V1_APP_ACTIVITY_FLAG_TRAY_ITEM);

  std::vector<std::pair<uint32_t, uint32_t>> DesktopShell::appActivities() const {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    out.reserve(m_appActivity.size());
    for (const auto& [pid, activity] : m_appActivity) {
      out.emplace_back(pid, activity.flags);
    }
    return out;
  }

  void DesktopShell::handleAppActivity(wl_client*, wl_resource* resource, uint32_t pid, uint32_t flags) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr) {
      return;
    }
    if (flags == 0) {
      if (self->m_appActivity.erase(pid) != 0) {
        kLog.debug("app activity pid={} cleared", pid);
        self->m_context.model.ports.activity->scheduleQos();
      }
      return;
    }
    if (const auto it = self->m_appActivity.find(pid);
        it != self->m_appActivity.end() && it->second.flags == flags && it->second.owner == resource) {
      return;
    }
    std::error_code ec;
    if (!std::filesystem::exists("/proc/" + std::to_string(pid), ec)) {
      kLog.debug("app activity for pid {} dropped: no such process", pid);
      return;
    }
    if (self->m_appActivity.size() >= kMaxAppActivity && !self->m_appActivity.contains(pid)) {
      kLog.warn("app activity for pid {} dropped: {} pids stored", pid, kMaxAppActivity);
      return;
    }
    self->m_appActivity[pid] = {flags, resource};
    kLog.debug("app activity pid={} flags={}", pid, flags);
    self->m_context.model.ports.activity->scheduleQos();
  }

  void DesktopShell::handleKey(wl_client*, wl_resource* resource, uint32_t keysym, uint32_t state) {
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED && state != WL_KEYBOARD_KEY_STATE_RELEASED) {
      wl_resource_post_error(resource, DSK_SHELL_V1_ERROR_INVALID_KEY_STATE, "invalid key state %u", state);
      return;
    }
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr) {
      return;
    }
    if (self->m_context.model.session.locked()) {
      static bool logged = false;
      if (!std::exchange(logged, true)) {
        kLog.warn("key dropped: the session is locked");
      }
      return;
    }
    Keyboard* keyboard = self->m_context.keyboards.synthetic();
    if (keyboard == nullptr) {
      kLog.debug("key dropped: no keyboard");
      return;
    }
    if (state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      const auto pressed = self->m_pressedKeys.find(keysym);
      if (pressed != self->m_pressedKeys.end()) {
        self->m_context.keys.injectKeycode(*keyboard, pressed->second, state);
        self->m_pressedKeys.erase(pressed);
      }
      return;
    }
    if (self->m_pressedKeys.contains(keysym)) {
      return;
    }
    if (const std::optional<uint32_t> keycode = self->m_context.keys.injectKeysym(*keyboard, keysym, state)) {
      self->m_pressedKeys[keysym] = *keycode;
    } else {
      kLog.debug("key dropped: no key for it or the keyboard is captured");
    }
  }

  void DesktopShell::releaseKeys() {
    Keyboard* keyboard = m_context.keyboards.synthetic();
    for (const auto& [keysym, keycode] : m_pressedKeys) {
      if (keyboard != nullptr) {
        m_context.keys.injectKeycode(*keyboard, keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
      }
    }
    m_pressedKeys.clear();
  }

  void DesktopShell::handleInsertText(wl_client*, wl_resource* resource, const char* text) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr) {
      return;
    }
    if (self->m_context.model.session.locked()) {
      static bool logged = false;
      if (!std::exchange(logged, true)) {
        kLog.warn("insert_text dropped: the session is locked");
      }
      return;
    }
    self->insertText(text);
  }

  void DesktopShell::insertText(std::string_view text) {
    if (m_context.parts.inputMethodRelay->commitText(text)) {
      return;
    }
    Keyboard* keyboard = m_context.keyboards.synthetic();
    if (keyboard == nullptr) {
      kLog.debug("insert_text dropped: no text input and no keyboard");
      return;
    }
    // No text input is enabled, so type the text as key presses.
    m_context.keys.typeText(*keyboard, text);
  }

  void DesktopShell::handleDictateStart(wl_client* /*client*/, wl_resource* resource) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr) {
      return;
    }
    if (self->m_context.model.session.locked() || !self->m_context.requests.sessionActive()) {
      dsk_shell_v1_send_dictation_state(resource, DSK_SHELL_V1_DICTATION_OFF);
      return;
    }
    if (self->m_dictationOwner != nullptr && self->m_dictationOwner != resource) {
      dsk_shell_v1_send_dictation_state(self->m_dictationOwner, DSK_SHELL_V1_DICTATION_OFF);
    }
    self->m_dictationOwner = resource;
    self->m_context.parts.inputMethodRelay->startDictation();
  }

  void DesktopShell::handleDictatePreedit(wl_client* /*client*/, wl_resource* resource, const char* text) {
    DesktopShell* self = shellFrom(resource);
    if (self != nullptr && self->m_dictationOwner == resource && dictationTextFits(text)) {
      self->m_context.parts.inputMethodRelay->dictatePreedit(text);
    }
  }

  void DesktopShell::handleDictateCommit(wl_client* /*client*/, wl_resource* resource, const char* text) {
    DesktopShell* self = shellFrom(resource);
    if (self != nullptr && self->m_dictationOwner == resource && dictationTextFits(text)) {
      self->m_context.parts.inputMethodRelay->dictateCommit(text);
    }
  }

  void DesktopShell::handleDictateEnd(wl_client* /*client*/, wl_resource* resource) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr) {
      return;
    }
    if (self->m_dictationOwner == resource) {
      self->m_context.parts.inputMethodRelay->endDictation();
    } else {
      dsk_shell_v1_send_dictation_state(resource, DSK_SHELL_V1_DICTATION_OFF);
    }
  }

  void DesktopShell::setDictationState(DictationState state) {
    if (m_dictationOwner == nullptr) {
      return;
    }
    dsk_shell_v1_send_dictation_state(m_dictationOwner, static_cast<uint32_t>(state));
    if (state == DictationState::Off) {
      m_dictationOwner = nullptr;
    }
  }

  void DesktopShell::sendLargeText(uint32_t serial, const LargeTextSpot& spot) {
    for (wl_resource* resource : m_resources) {
      if (wl_resource_get_version(resource) >= DSK_SHELL_V1_LARGE_TEXT_SINCE_VERSION) {
        dsk_shell_v1_send_large_text(
            resource, serial, spot.pid, spot.title.c_str(), spot.x, spot.y, spot.output.c_str(), spot.outputX,
            spot.outputY
        );
      }
    }
  }

  void DesktopShell::sendLargeTextEnd() {
    for (wl_resource* resource : m_resources) {
      if (wl_resource_get_version(resource) >= DSK_SHELL_V1_LARGE_TEXT_END_SINCE_VERSION) {
        dsk_shell_v1_send_large_text_end(resource);
      }
    }
  }

  void DesktopShell::handleLargeTextAnswer(
      wl_client* /*client*/, wl_resource* resource, uint32_t serial, uint32_t shown
  ) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr) {
      return;
    }
    if (LargeTextPart* reader = self->m_context.above.largeText.get(); reader != nullptr) {
      reader->answer(serial, shown != 0);
    }
  }

  bool DesktopShell::sendClipboardBlocked(uint32_t serial, const std::string& app) {
    if (m_context.model.session.locked()) {
      return false;
    }
    bool sent = false;
    for (wl_resource* resource : m_sessionShells) {
      if (wl_resource_get_version(resource) >= DSK_SHELL_V1_CLIPBOARD_BLOCKED_SINCE_VERSION) {
        dsk_shell_v1_send_clipboard_blocked(resource, serial, app.c_str());
        sent = true;
      }
    }
    if (sent) {
      kLog.info("a background copy waits for the user: app='{}' serial={}", app, serial);
    }
    return sent;
  }

  void DesktopShell::sendClipboardBlockedEnd(uint32_t serial) {
    for (wl_resource* resource : m_sessionShells) {
      if (wl_resource_get_version(resource) >= DSK_SHELL_V1_CLIPBOARD_BLOCKED_END_SINCE_VERSION) {
        dsk_shell_v1_send_clipboard_blocked_end(resource, serial);
      }
    }
  }

  void DesktopShell::handleClipboardAnswer(
      wl_client* /*client*/, wl_resource* resource, uint32_t serial, uint32_t allow
  ) {
    DesktopShell* self = shellFrom(resource);
    if (self != nullptr && std::ranges::contains(self->m_sessionShells, resource)) {
      self->m_clipboardGate->answer(serial, allow != 0);
    }
  }

  void DesktopShell::sendLockKeys(wl_resource* resource) const {
    dsk_shell_v1_send_lock_keys(resource, m_capsLock ? 1 : 0, m_numLock ? 1 : 0, m_scrollLock ? 1 : 0);
  }

  const struct dsk_shell_v1_interface DesktopShell::kImplementation = {
      .destroy = DesktopShell::handleDestroy,
      .app_activity = DesktopShell::handleAppActivity,
      .insert_text = DesktopShell::handleInsertText,
      .key = DesktopShell::handleKey,
      .get_global_shortcuts_session = DesktopShell::handleGetGlobalShortcutsSession,
      .sleep_ready = DesktopShell::handleSleepReady,
      .freeze_frame = DesktopShell::handleFreezeFrame,
      .thaw_frame = DesktopShell::handleThawFrame,
      .name_token = DesktopShell::handleNameToken,
      .register_settings = DesktopShell::handleRegisterSettings,
      .present_settings = DesktopShell::handlePresentSettings,
      .register_activity = DesktopShell::handleRegisterActivity,
      .present_activity = DesktopShell::handlePresentActivity,
      .register_wallpaper = DesktopShell::handleRegisterWallpaper,
      .present_wallpaper = DesktopShell::handlePresentWallpaper,
      .peek = DesktopShell::handlePeek,
      .end_peek = DesktopShell::handleEndPeek,
      .follow_text_input = DesktopShell::handleFollowTextInput,
      .pick_hover_click = DesktopShell::handlePickHoverClick,
      .set_hover_click_panel = DesktopShell::handleSetHoverClickPanel,
      .zoom_rect = DesktopShell::handleZoomRect,
      .dictate_start = DesktopShell::handleDictateStart,
      .dictate_preedit = DesktopShell::handleDictatePreedit,
      .dictate_commit = DesktopShell::handleDictateCommit,
      .dictate_end = DesktopShell::handleDictateEnd,
      .large_text_answer = DesktopShell::handleLargeTextAnswer,
      .set_text_input_taps = DesktopShell::handleSetTextInputTaps,
      .set_on_screen_keyboard = DesktopShell::handleSetOnScreenKeyboard,
      .capture_still = DesktopShell::handleCaptureStill,
      .get_area_scroller = DesktopShell::handleGetAreaScroller,
      .clipboard_answer = DesktopShell::handleClipboardAnswer,
      .set_on_screen_keyboard_room = DesktopShell::handleSetOnScreenKeyboardRoom,
  };

  void DesktopShell::handleGetAreaScroller(
      wl_client* client, wl_resource* resource, uint32_t id, wl_resource* output, int32_t x, int32_t y
  ) {
    DesktopShell* self = shellFrom(resource);
    if (self != nullptr) {
      self->m_areaScroller->create(client, id, output, x, y, self->m_context.requests.isSessionShell(client));
    }
  }

  void DesktopShell::handleCaptureStill(wl_client* client, wl_resource* resource, uint32_t id, uint32_t options) {
    DesktopShell* self = shellFrom(resource);
    if (self != nullptr && self->m_context.parts.stillCapture != nullptr) {
      self->m_context.parts.stillCapture->create(
          client, id, (options & DSK_SHELL_V1_STILL_OPTION_POINTER) != 0,
          (options & DSK_SHELL_V1_STILL_OPTION_SHARED_MEMORY) != 0
      );
    }
  }

  void DesktopShell::handlePeek(wl_client* /*client*/, wl_resource* resource, const char* identifier) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr || identifier == nullptr || self->m_context.model.session.locked()) {
      return;
    }
    // The overview owns window opacity while it is open.
    if (const OverviewPart* overview = self->m_context.above.overview.get();
        overview != nullptr && overview->active()) {
      return;
    }
    const std::string_view id(identifier);
    View* target = nullptr;
    for (const auto& view : self->m_context.model.windows.all()) {
      const char* viewId = view->extForeignIdentifier();
      if (view->mapped() && viewId != nullptr && id == viewId) {
        target = view.get();
        break;
      }
    }
    // A minimized window or one on a hidden workspace has nothing on screen to show.
    if (target == nullptr || !target->shown()
        || std::ranges::any_of(self->m_peeked, [target](const Ref<View>& ref) { return ref == target; })) {
      return;
    }
    self->m_peeked.emplace_back(target);
    self->m_peekOwner = resource;
    self->applyPeek();
  }

  void DesktopShell::handleEndPeek(wl_client* /*client*/, wl_resource* resource) {
    if (DesktopShell* self = shellFrom(resource); self != nullptr && self->m_peekOwner == resource) {
      self->endPeek();
    }
  }

  void DesktopShell::handleSetTextInputTaps(wl_client* /*client*/, wl_resource* resource, uint32_t kinds) {
    static_assert(
        static_cast<uint32_t>(TextFieldTap::Contact::Finger) == DSK_SHELL_V1_TEXT_INPUT_TAP_TOUCH
        && static_cast<uint32_t>(TextFieldTap::Contact::Pen) == DSK_SHELL_V1_TEXT_INPUT_TAP_PEN
        && static_cast<uint32_t>(TextFieldTap::Contact::Pointer) == DSK_SHELL_V1_TEXT_INPUT_TAP_POINTER
    );
    constexpr uint32_t kKnown =
        DSK_SHELL_V1_TEXT_INPUT_TAP_TOUCH | DSK_SHELL_V1_TEXT_INPUT_TAP_PEN | DSK_SHELL_V1_TEXT_INPUT_TAP_POINTER;
    if ((kinds & ~kKnown) != 0) {
      wl_resource_post_error(
          resource, DSK_SHELL_V1_ERROR_INVALID_TEXT_INPUT_TAP, "unknown text_input_tap bits %u", kinds
      );
      return;
    }
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr) {
      return;
    }
    self->m_tapOwner = resource;
    if (InputMethodRelay* relay = self->m_context.parts.inputMethodRelay.get()) {
      relay->setTapContacts(kinds);
    }
  }

  void DesktopShell::handleSetOnScreenKeyboard(
      wl_client* /*client*/, wl_resource* resource, wl_resource* surface, int32_t x, int32_t y, int32_t width,
      int32_t height
  ) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr || (surface == nullptr && self->m_keyboardOwner != resource)) {
      return;
    }
    self->m_keyboardOwner = surface != nullptr ? resource : nullptr;
    if (KeyboardLift* lift = self->m_context.parts.keyboardLift.get()) {
      lift->set(
          surface != nullptr ? wlr_surface_from_resource(surface) : nullptr,
          wlr_box{.x = x, .y = y, .width = width, .height = height}
      );
    }
  }

  void DesktopShell::handleSetOnScreenKeyboardRoom(wl_client* /*client*/, wl_resource* resource, uint32_t around) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr || (around == 0 && self->m_keyboardRoomOwner != resource)) {
      return;
    }
    self->m_keyboardRoomOwner = around != 0 ? resource : nullptr;
    if (KeyboardLift* lift = self->m_context.parts.keyboardLift.get()) {
      lift->setRoom(around != 0);
    }
  }

  void DesktopShell::handleFollowTextInput(wl_client* /*client*/, wl_resource* resource, uint32_t follow) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr || (follow == 0 && self->m_textInputFollower != resource)) {
      return;
    }
    self->m_textInputFollower = follow != 0 ? resource : nullptr;
    if (InputMethodRelay* relay = self->m_context.parts.inputMethodRelay.get()) {
      relay->followTextInputs(self->m_textInputFollower != nullptr);
    }
  }

  void DesktopShell::endPeek() {
    if (m_peekOwner == nullptr) {
      return;
    }
    m_peeked.clear();
    m_peekOwner = nullptr;
    applyPeek();
  }

  void DesktopShell::viewHidden(const View* view) {
    m_areaScroller->viewHidden(view);
    if (m_peekOwner == nullptr) {
      return;
    }
    // An unmapping window has already dropped its Refs, so an empty one counts as that window.
    if (std::erase_if(m_peeked, [view](const Ref<View>& ref) { return !ref || ref == view; }) != 0) {
      applyPeek();
    }
  }

  void DesktopShell::applyPeek() {
    std::erase_if(m_peeked, [](const Ref<View>& ref) { return !ref; });
    const bool peeking = !m_peeked.empty();
    const auto peeked = [this](const View* view) {
      // A dialog shows with the window it is attached to.
      for (; view != nullptr; view = view->attachedTo()) {
        if (std::ranges::any_of(m_peeked, [view](const Ref<View>& ref) { return ref == view; })) {
          return true;
        }
      }
      return false;
    };
    for (const auto& view : m_context.model.windows.all()) {
      view->setPeekHidden(peeking && !peeked(view.get()));
    }
  }

  void DesktopShell::handleFreezeFrame(wl_client* /*client*/, wl_resource* resource, uint32_t serial) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr) {
      return;
    }
    self->m_freezeOwner = resource;
    self->m_freezeSerial = serial;
    for (const auto& output : self->m_context.model.screens.all()) {
      output->onThemeFreeze(serial);
    }
    self->outputFrozen();
  }

  void DesktopShell::handleThawFrame(wl_client* /*client*/, wl_resource* resource, uint32_t serial) {
    if (DesktopShell* self = shellFrom(resource); self != nullptr) {
      for (const auto& output : self->m_context.model.screens.all()) {
        output->onThemeThaw(serial);
      }
    }
  }

  void DesktopShell::handleNameToken(wl_client* /*client*/, wl_resource* resource, uint32_t grant, const char* token) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr) {
      return;
    }
    if (!self->m_grants.take(grant, resource, monotonicMs())) {
      kLog.debug("name_token grant={} token='{}' ignored: no open grant", grant, token);
      return;
    }
    self->m_context.requests.trustActivationToken(token);
  }

  DesktopShell::UtilityRegistration& DesktopShell::registration(UtilityShortcutRole role) {
    switch (role) {
      case UtilityShortcutRole::Settings:
        return m_settings;
      case UtilityShortcutRole::Activity:
        return m_activity;
      case UtilityShortcutRole::Wallpaper:
        return m_wallpaper;
    }
    std::unreachable();
  }

  void DesktopShell::handleRegisterSettings(wl_client* client, wl_resource* resource, wl_resource* surface) {
    registerUtility(UtilityShortcutRole::Settings, client, resource, surface);
  }

  void DesktopShell::handleRegisterActivity(wl_client* client, wl_resource* resource, wl_resource* surface) {
    registerUtility(UtilityShortcutRole::Activity, client, resource, surface);
  }

  void DesktopShell::handleRegisterWallpaper(wl_client* client, wl_resource* resource, wl_resource* surface) {
    registerUtility(UtilityShortcutRole::Wallpaper, client, resource, surface);
  }

  void DesktopShell::registerUtility(
      UtilityShortcutRole role, wl_client* client, wl_resource* resource, wl_resource* surface
  ) {
    DesktopShell* self = shellFrom(resource);
    if (!self
        || !self->m_context.requests.isSessionShell(client)
        || !surface
        || wl_resource_get_client(surface) != client) {
      return;
    }
    UtilityRegistration& slot = self->registration(role);
    if (slot.view) {
      return;
    }
    wlr_surface* root = wlr_surface_from_resource(surface);
    View* view = View::fromSurface(root);
    if (!view || !view->toplevel() || view->rootSurface() != root || view->placementRoot() != view
        || !matchesUtilityRole(*view, role) || self->m_settings.view.get() == view
        || self->m_activity.view.get() == view || self->m_wallpaper.view.get() == view) {
      return;
    }
    self->cancelUtilityShortcut();
    slot.owner = resource;
    slot.view = view; // Ref expires at unmap, including a subsequent remap of this wl_surface.
  }

  void DesktopShell::cancelUtilityShortcut() {
    m_shortcut.cancel();
    m_presentation = {};
  }

  bool DesktopShell::offerUtilityShortcut(UtilityShortcutRole role) {
    cancelUtilityShortcut();
    const UtilityRegistration& slot = registration(role);
    if (!slot.view || !slot.owner || !m_context.requests.isSessionShell(wl_resource_get_client(slot.owner))) {
      return role == UtilityShortcutRole::Wallpaper && presentWallpaperApp();
    }
    Workspace* target = m_context.requests.utilityShortcutTarget(*slot.view);
    if (!target) {
      return false;
    }
    m_presentation = {
        .seat = m_context.above.seat.get(),
        .source = slot.view->workspace(),
        .target = target,
        .output = target->group()->output(),
        .config = configStore().generation(),
    };
    const auto serial = m_shortcut.offer(slot.owner, role, monotonicMs());
    switch (role) {
      case UtilityShortcutRole::Settings:
        dsk_shell_v1_send_settings_shortcut(slot.owner, serial);
        break;
      case UtilityShortcutRole::Activity:
        dsk_shell_v1_send_activity_shortcut(slot.owner, serial);
        break;
      case UtilityShortcutRole::Wallpaper:
        dsk_shell_v1_send_wallpaper_shortcut(slot.owner, serial);
        break;
    }
    return true;
  }

  // The Wallpaper app is not the shell's client, so no surface is registered and there is no one to ask.
  bool DesktopShell::presentWallpaperApp() {
    View* view = nullptr;
    for (const auto& candidate : m_context.model.windows.all()) {
      if (candidate->mapped() && candidate->toplevel() && candidate->placementRoot() == candidate.get()
          && matchesUtilityRole(*candidate, UtilityShortcutRole::Wallpaper)
          && (view == nullptr || candidate->focusSerial() > view->focusSerial())) {
        view = candidate.get();
      }
    }
    Workspace* target = view != nullptr ? m_context.requests.utilityShortcutTarget(*view) : nullptr;
    if (target == nullptr) {
      return false;
    }
    if (!hasGrabbingPopup(*view)) {
      m_context.requests.presentUtility(*view, *target);
    }
    return true;
  }

  void DesktopShell::handlePresentSettings(
      wl_client* client, wl_resource* resource, uint32_t serial, wl_resource* surface
  ) {
    presentUtility(UtilityShortcutRole::Settings, client, resource, serial, surface);
  }

  void DesktopShell::handlePresentActivity(
      wl_client* client, wl_resource* resource, uint32_t serial, wl_resource* surface
  ) {
    presentUtility(UtilityShortcutRole::Activity, client, resource, serial, surface);
  }

  void DesktopShell::handlePresentWallpaper(
      wl_client* client, wl_resource* resource, uint32_t serial, wl_resource* surface
  ) {
    presentUtility(UtilityShortcutRole::Wallpaper, client, resource, serial, surface);
  }

  void DesktopShell::presentUtility(
      UtilityShortcutRole role, wl_client* client, wl_resource* resource, uint32_t serial, wl_resource* surface
  ) {
    DesktopShell* self = shellFrom(resource);
    if (!self || !self->m_shortcut.take(resource, role, serial, monotonicMs())) {
      return;
    }
    const Presentation offer = std::exchange(self->m_presentation, Presentation{});
    const PolicyContext& context = self->m_context;
    const UtilityRegistration& slot = self->registration(role);
    View* view = slot.view.get();
    if (!surface
        || !view
        || !matchesUtilityRole(*view, role)
        || slot.owner != resource
        || !context.requests.isSessionShell(client)
        || wl_resource_get_client(surface) != client
        || view->rootSurface() != wlr_surface_from_resource(surface)
        || !offer.source
        || !offer.target
        || !offer.output
        || offer.seat != context.above.seat.get()
        || offer.config != configStore().generation()
        || offer.source.get() != view->workspace()
        || context.requests.utilityShortcutTarget(*view) != offer.target.get()
        || offer.target->group()->output() != offer.output.get()) {
      return;
    }
    context.requests.presentUtility(*view, *offer.target);
  }


  void DesktopShell::outputFrozen() {
    if (m_freezeOwner == nullptr || std::ranges::any_of(m_context.model.screens.all(), [](const auto& output) {
          return output->themeCapturing();
        })) {
      return;
    }
    dsk_shell_v1_send_frame_frozen(std::exchange(m_freezeOwner, nullptr), m_freezeSerial);
  }

  void DesktopShell::handleSleepReady(wl_client* /*client*/, wl_resource* resource) {
    if (DesktopShell* self = shellFrom(resource); self != nullptr) {
      self->m_context.requests.sleepReady();
    }
  }

  void DesktopShell::handleGetGlobalShortcutsSession(wl_client* client, wl_resource* resource, uint32_t id, const char* appId) {
    DesktopShell* self = shellFrom(resource);
    if (self == nullptr || self->m_context.parts.globalShortcuts == nullptr) {
      return;
    }
    self->m_context.parts.globalShortcuts->createSession(client, id, appId);
  }

  std::vector<pid_t> DesktopShell::clientPids() const {
    std::vector<pid_t> pids;
    for (wl_resource* resource : m_resources) {
      pid_t pid = 0;
      wl_client_get_credentials(wl_resource_get_client(resource), &pid, nullptr, nullptr);
      pids.push_back(pid);
    }
    return pids;
  }

  bool DesktopShell::boundBy(const wl_client* client) const {
    return std::ranges::any_of(m_resources, [client](wl_resource* resource) {
      return wl_resource_get_client(resource) == client;
    });
  }

} // namespace andromeda
