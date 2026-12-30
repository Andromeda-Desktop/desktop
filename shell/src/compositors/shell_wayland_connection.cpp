#include "compositors/shell_wayland_connection.h"

#include "clipboard/clipboard_service.h"
#include "compositors/virtual_keyboard_service.h"
#include "compositors/wayland_protocol_policy.h"
#include "core/log.h"
#include "desktop-unstable-v1-client-protocol.h"
#include "ext-data-control-v1-client-protocol.h"
#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
// Needs the ext-image-capture-source and ext-foreign-toplevel-list declarations above.
#include "andromeda-toplevel-thumbnail-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "ext-session-lock-v1-client-protocol.h"
#include "ext-workspace-v1-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-data-control-unstable-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "wlr-gamma-control-unstable-v1-client-protocol.h"
#include "wlr-output-power-management-unstable-v1-client-protocol.h"
#include "wlr-screencopy-unstable-v1-client-protocol.h"

#include <algorithm>
#include <utility>

namespace {

  constexpr std::uint32_t kExtWorkspaceManagerVersion = 1;
  constexpr std::uint32_t kWlrForeignToplevelManagerVersion = 3;
  constexpr std::uint32_t kExtForeignToplevelListVersion = 1;
  constexpr std::uint32_t kExtSessionLockManagerVersion = 1;
  constexpr std::uint32_t kVirtualKeyboardManagerVersion = 1;
  constexpr std::uint32_t kGammaControlManagerVersion = 1;
  constexpr std::uint32_t kDesktopShellVersion = 21;
  constexpr std::uint32_t kScreencopyManagerVersion = 3;
  constexpr std::uint32_t kImageCopyCaptureManagerVersion = 1;
  constexpr std::uint32_t kOutputImageCaptureSourceManagerVersion = 1;
  constexpr std::uint32_t kForeignToplevelImageCaptureSourceManagerVersion = 1;
  constexpr std::uint32_t kToplevelThumbnailManagerVersion = 1;

  constexpr Logger kLog("wayland");

  void shellAction(void* data, dsk_shell_v1* /*shell*/, const char* command) {
    auto* self = static_cast<ShellWaylandConnection*>(data);
    self->onShellAction(command, 0);
  }

  void shellUserAction(void* data, dsk_shell_v1* /*shell*/, const char* command, std::uint32_t grant) {
    auto* self = static_cast<ShellWaylandConnection*>(data);
    self->onShellAction(command, grant);
  }

  void shellLockKeys(void* data, dsk_shell_v1* /*shell*/, uint32_t caps, uint32_t num, uint32_t scroll) {
    auto* self = static_cast<ShellWaylandConnection*>(data);
    self->onCompositorLockKeys({.capsLock = caps != 0, .numLock = num != 0, .scrollLock = scroll != 0});
  }

  void shellBell(void* data, dsk_shell_v1* /*shell*/, const char* appId) {
    auto* self = static_cast<ShellWaylandConnection*>(data);
    self->onShellBell(appId);
  }

  void shellTextInputState(
      void* data, dsk_shell_v1* /*shell*/, uint32_t enabled, uint32_t purpose, uint32_t hint, int32_t x, int32_t y,
      int32_t width, int32_t height
  ) {
    auto* self = static_cast<ShellWaylandConnection*>(data);
    self->onShellTextInputState({
        .enabled = enabled != 0, .purpose = purpose, .hint = hint, .x = x, .y = y, .width = width, .height = height
    });
  }

  void shellTextInputTapped(void* data, dsk_shell_v1* /*shell*/) {
    static_cast<ShellWaylandConnection*>(data)->onShellTextInputTapped();
  }

  void shellRelock(void* data, dsk_shell_v1* /*shell*/) { static_cast<ShellWaylandConnection*>(data)->onShellRelock(); }

  void shellRecovered(void* data, dsk_shell_v1* /*shell*/) {
    static_cast<ShellWaylandConnection*>(data)->onShellRecovered();
  }

  void shellRestarted(void* data, dsk_shell_v1* /*shell*/) {
    static_cast<ShellWaylandConnection*>(data)->onShellRestarted();
  }

  void shellFrameFrozen(void* data, dsk_shell_v1* /*shell*/, std::uint32_t serial) {
    static_cast<ShellWaylandConnection*>(data)->onShellFrameFrozen(serial);
  }

  constexpr dsk_shell_v1_listener kShellListener = {
      .action = shellAction,
      .lock_keys = shellLockKeys,
      .bell = shellBell,
      .text_input_state = shellTextInputState,
      .relock = shellRelock,
      .recovered = shellRecovered,
      .restarted = shellRestarted,
      .frame_frozen = shellFrameFrozen,
      .user_action = shellUserAction,
      .drag_location = [](void* data, dsk_shell_v1*, uint32_t id, const char* output, uint32_t right, uint32_t, uint32_t own) {
        static_cast<ShellWaylandConnection*>(data)->onShelfDrag({.id = id, .output = output, .right = right != 0, .own = own != 0});
      },
      .drag_ended = [](void* data, dsk_shell_v1*, uint32_t id, uint32_t dropped, uint32_t alt) {
        static_cast<ShellWaylandConnection*>(data)->onShelfDrag({.id = id, .ended = true, .dropped = dropped != 0, .alt = alt != 0});
      },
      .settings_shortcut = [](void* data, dsk_shell_v1*, uint32_t serial) {
        static_cast<ShellWaylandConnection*>(data)->onSettingsShortcut(serial);
      },
      .activity_shortcut = [](void* data, dsk_shell_v1*, uint32_t serial) {
        static_cast<ShellWaylandConnection*>(data)->onActivityShortcut(serial);
      },
      // Only a client that registered a picker surface gets this event, and the shell registers none.
      .wallpaper_shortcut = [](void*, dsk_shell_v1*, uint32_t) {},
      .text_input_tapped = shellTextInputTapped,
      .accessibility_state =
          [](void* data, dsk_shell_v1*, uint32_t /*features*/, uint32_t latched, uint32_t locked) {
            static_cast<ShellWaylandConnection*>(data)->onStickyModifiers({.latched = latched, .locked = locked});
          },
      .accessibility_toggled =
          [](void* data, dsk_shell_v1*, uint32_t feature, uint32_t enabled) {
            static_cast<ShellWaylandConnection*>(data)->onAccessibilityToggled(feature, enabled != 0);
          },
      .hover_click_state =
          [](void* data, dsk_shell_v1*, uint32_t enabled, uint32_t action, uint32_t sticky, uint32_t paused) {
            static_cast<ShellWaylandConnection*>(data)->onHoverClickState(
                {.enabled = enabled != 0, .action = action, .sticky = sticky != 0, .paused = paused != 0}
            );
          },
      .zoom_follow = [](void* data, dsk_shell_v1*, uint32_t sources) {
        static_cast<ShellWaylandConnection*>(data)->onZoomFollow(sources);
      },
      .dictation_state = [](void* data, dsk_shell_v1*, uint32_t state) {
        static_cast<ShellWaylandConnection*>(data)->onDictationState(state);
      },
      .large_text =
          [](void* data, dsk_shell_v1*, uint32_t serial, uint32_t pid, const char* title, int32_t x, int32_t y,
             const char* output, int32_t outputX, int32_t outputY) {
            static_cast<ShellWaylandConnection*>(data)->onLargeText(
                {.serial = serial,
                 .pid = pid,
                 .title = title,
                 .x = x,
                 .y = y,
                 .output = output,
                 .outputX = outputX,
                 .outputY = outputY}
            );
          },
      .large_text_end = [](void* data, dsk_shell_v1*) {
        static_cast<ShellWaylandConnection*>(data)->onLargeTextEnd();
      },
      .clipboard_blocked = [](void* data, dsk_shell_v1*, uint32_t serial, const char* app) {
        static_cast<ShellWaylandConnection*>(data)->onClipboardBlocked(serial, app);
      },
      .clipboard_blocked_end = [](void* data, dsk_shell_v1*, uint32_t serial) {
        static_cast<ShellWaylandConnection*>(data)->onClipboardBlockedEnd(serial);
      },
  };

  template <typename T> T* bindAs(wl_registry* registry, std::uint32_t name, const wl_interface& iface, std::uint32_t version) {
    return static_cast<T*>(wl_registry_bind(registry, name, &iface, version));
  }

} // namespace

// One dsk_global_shortcuts_session_v1. A bind is fenced by a wl_display.sync sent before it: the compositor handles
// both in one batch, so done, cancelled and revoked that arrive before the fence describe the earlier binding.
class WaylandGlobalShortcutsSession final : public GlobalShortcutsSession {
public:
  WaylandGlobalShortcutsSession(
      ShellWaylandConnection& owner, dsk_global_shortcuts_session_v1* proxy, GlobalShortcutsEvents events
  )
      : m_owner(owner), m_proxy(proxy), m_events(std::move(events)) {
    dsk_global_shortcuts_session_v1_add_listener(m_proxy, &kListener, this);
    m_owner.m_globalShortcutsSessions.push_back(this);
  }

  ~WaylandGlobalShortcutsSession() override {
    detach();
    std::erase(m_owner.m_globalShortcutsSessions, this);
  }

  WaylandGlobalShortcutsSession(const WaylandGlobalShortcutsSession&) = delete;
  WaylandGlobalShortcutsSession& operator=(const WaylandGlobalShortcutsSession&) = delete;

  void bind(const std::vector<GlobalShortcut>& shortcuts) override {
    if (m_proxy == nullptr) {
      return;
    }
    if (m_fence != nullptr) {
      wl_callback_destroy(m_fence);
    }
    m_fence = wl_display_sync(m_owner.display());
    wl_callback_add_listener(m_fence, &kFenceListener, this);
    for (const GlobalShortcut& shortcut : shortcuts) {
      dsk_global_shortcuts_session_v1_add_shortcut(
          m_proxy, shortcut.id.c_str(), shortcut.description.c_str(), shortcut.trigger.c_str()
      );
    }
    dsk_global_shortcuts_session_v1_bind(m_proxy);
    m_list.clear();
  }

  // Runs before the display goes away; the session then stays inert.
  void detach() {
    if (m_fence != nullptr) {
      wl_callback_destroy(m_fence);
      m_fence = nullptr;
    }
    if (m_proxy != nullptr) {
      dsk_global_shortcuts_session_v1_destroy(m_proxy);
      m_proxy = nullptr;
    }
  }

private:
  static WaylandGlobalShortcutsSession& self(void* data) { return *static_cast<WaylandGlobalShortcutsSession*>(data); }

  static void onShortcut(
      void* data, dsk_global_shortcuts_session_v1* /*proxy*/, const char* id, const char* description,
      const char* trigger, std::uint32_t conflict
  ) {
    auto& session = self(data);
    if (session.m_fence == nullptr) {
      session.m_list.push_back({.id = id, .description = description, .trigger = trigger, .conflict = conflict});
    }
  }

  static void onDone(void* data, dsk_global_shortcuts_session_v1* /*proxy*/) {
    auto& session = self(data);
    if (session.m_fence == nullptr) {
      session.m_events.done(std::exchange(session.m_list, {}));
    }
  }

  static void onCancelled(void* data, dsk_global_shortcuts_session_v1* /*proxy*/) {
    auto& session = self(data);
    if (session.m_fence == nullptr) {
      session.m_events.cancelled();
    }
  }

  static void onRevoked(void* data, dsk_global_shortcuts_session_v1* /*proxy*/) {
    auto& session = self(data);
    if (session.m_fence == nullptr) {
      session.m_events.revoked();
    }
  }

  static void onActivated(void* data, dsk_global_shortcuts_session_v1* /*proxy*/, const char* id, std::uint32_t time) {
    self(data).m_events.activated(id, time);
  }

  static void
  onDeactivated(void* data, dsk_global_shortcuts_session_v1* /*proxy*/, const char* id, std::uint32_t time) {
    self(data).m_events.deactivated(id, time);
  }

  static void onFence(void* data, wl_callback* callback, std::uint32_t /*serial*/) {
    auto& session = self(data);
    wl_callback_destroy(callback);
    session.m_fence = nullptr;
    session.m_list.clear();
  }

  static constexpr dsk_global_shortcuts_session_v1_listener kListener = {
      .shortcut = onShortcut,
      .done = onDone,
      .cancelled = onCancelled,
      .revoked = onRevoked,
      .activated = onActivated,
      .deactivated = onDeactivated,
  };
  static constexpr wl_callback_listener kFenceListener = {.done = onFence};

  ShellWaylandConnection& m_owner;
  dsk_global_shortcuts_session_v1* m_proxy;
  wl_callback* m_fence = nullptr;
  GlobalShortcutsEvents m_events;
  std::vector<GlobalShortcut> m_list;
};

std::unique_ptr<GlobalShortcutsSession>
ShellWaylandConnection::open(const std::string& appId, GlobalShortcutsEvents events) {
  if (m_desktopShell == nullptr
      || dsk_shell_v1_get_version(m_desktopShell) < DSK_SHELL_V1_GET_GLOBAL_SHORTCUTS_SESSION_SINCE_VERSION) {
    return nullptr;
  }
  return std::make_unique<WaylandGlobalShortcutsSession>(
      *this, dsk_shell_v1_get_global_shortcuts_session(m_desktopShell, appId.c_str()), std::move(events)
  );
}

ShellWaylandConnection::ShellWaylandConnection(Purpose purpose) : WaylandConnection(purpose) {}

// The base destructor cannot reach the override, so release shell globals before the display closes.
ShellWaylandConnection::~ShellWaylandConnection() { cleanupExtensions(); }

void ShellWaylandConnection::setWorkspaceManagerCallbacks(
    std::function<void(ext_workspace_manager_v1*)> extWorkspace
) {
  m_extWorkspaceManagerCallback = std::move(extWorkspace);
}

void ShellWaylandConnection::setToplevelChangeCallback(ChangeCallback callback) {
  m_toplevelsHandler.setChangeCallback(callback);
  m_extForeignToplevels.setChangeCallback(std::move(callback));
}

void ShellWaylandConnection::setToplevelTitleCallback(std::function<void(bool active)> callback) {
  if (!callback) {
    m_toplevelsHandler.setTitleCallback({});
    m_extForeignToplevels.setTitleCallback({});
    return;
  }
  m_toplevelsHandler.setTitleCallback(callback);
  // With the wlr manager bound it reports every title too, so the ext copy is dropped.
  m_extForeignToplevels.setTitleCallback([this, callback = std::move(callback)] {
    if (!m_toplevelsHandler.bound()) {
      callback(true);
    }
  });
}

void ShellWaylandConnection::setShellActionCallback(
    std::function<void(const std::string& command, std::uint32_t grant)> callback
) {
  m_shellActionCallback = std::move(callback);
  if (m_shellActionCallback) {
    for (const std::string& command : std::exchange(m_earlyShellActions, {})) {
      m_shellActionCallback(command, 0);
    }
  }
}

void ShellWaylandConnection::setShellBellCallback(std::function<void(const std::string& appId)> callback) {
  m_shellBellCallback = std::move(callback);
}

void ShellWaylandConnection::setCompositorLockKeysCallback(ChangeCallback callback) {
  m_compositorLockKeysCallback = std::move(callback);
}

void ShellWaylandConnection::setTextInputStateCallback(std::function<void(const TextInputState& state)> callback) {
  m_textInputStateCallback = std::move(callback);
}

void ShellWaylandConnection::followTextInput(bool follow) {
  if (m_desktopShell != nullptr
      && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_FOLLOW_TEXT_INPUT_SINCE_VERSION) {
    dsk_shell_v1_follow_text_input(m_desktopShell, follow ? 1 : 0);
  }
}

void ShellWaylandConnection::setTextInputTappedCallback(ChangeCallback callback) {
  m_textInputTappedCallback = std::move(callback);
}

void ShellWaylandConnection::setTextInputTaps(std::uint32_t kinds) {
  if (m_textInputTaps == kinds) {
    return;
  }
  m_textInputTaps = kinds;
  sendTextInputTaps();
}

void ShellWaylandConnection::sendTextInputTaps() {
  if (m_textInputTaps.has_value()
      && m_desktopShell != nullptr
      && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_SET_TEXT_INPUT_TAPS_SINCE_VERSION) {
    dsk_shell_v1_set_text_input_taps(m_desktopShell, *m_textInputTaps);
  }
}

void ShellWaylandConnection::setOnScreenKeyboard(wl_surface* surface, int x, int y, int width, int height) {
  m_onScreenKeyboard = {.surface = surface, .x = x, .y = y, .width = width, .height = height};
  sendOnScreenKeyboard();
}

bool ShellWaylandConnection::hasOnScreenKeyboardRoom() const {
  return m_desktopShell != nullptr
      && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_SET_ON_SCREEN_KEYBOARD_ROOM_SINCE_VERSION;
}

void ShellWaylandConnection::setOnScreenKeyboardRoom(bool around) {
  if (m_onScreenKeyboardRoom != around) {
    m_onScreenKeyboardRoom = around;
    sendOnScreenKeyboardRoom();
  }
}

void ShellWaylandConnection::sendOnScreenKeyboardRoom() {
  if (hasOnScreenKeyboardRoom()) {
    dsk_shell_v1_set_on_screen_keyboard_room(m_desktopShell, m_onScreenKeyboardRoom ? 1 : 0);
  }
}

void ShellWaylandConnection::sendOnScreenKeyboard() {
  if (m_desktopShell != nullptr
      && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_SET_ON_SCREEN_KEYBOARD_SINCE_VERSION) {
    const OnScreenKeyboard& keyboard = m_onScreenKeyboard;
    dsk_shell_v1_set_on_screen_keyboard(
        m_desktopShell, keyboard.surface, keyboard.x, keyboard.y, keyboard.width, keyboard.height
    );
  }
}

void ShellWaylandConnection::setRelockCallback(std::function<void()> callback) {
  m_relockCallback = std::move(callback);
  if (m_relockCallback && std::exchange(m_relockPending, false)) {
    m_relockCallback();
  }
}

void ShellWaylandConnection::setRecoveredCallback(std::function<void()> callback) {
  m_recoveredCallback = std::move(callback);
}

bool ShellWaylandConnection::sendAppActivity(std::uint32_t pid, std::uint32_t flags) {
  if (m_desktopShell == nullptr || dsk_shell_v1_get_version(m_desktopShell) < DSK_SHELL_V1_APP_ACTIVITY_SINCE_VERSION) {
    return false;
  }
  dsk_shell_v1_app_activity(m_desktopShell, pid, flags);
  return true;
}

bool ShellWaylandConnection::sendSleepReady() {
  if (m_desktopShell == nullptr || dsk_shell_v1_get_version(m_desktopShell) < DSK_SHELL_V1_SLEEP_READY_SINCE_VERSION) {
    return false;
  }
  dsk_shell_v1_sleep_ready(m_desktopShell);
  return true;
}

bool ShellWaylandConnection::insertText(const std::string& text) {
  if (m_desktopShell == nullptr || dsk_shell_v1_get_version(m_desktopShell) < DSK_SHELL_V1_INSERT_TEXT_SINCE_VERSION) {
    return false;
  }
  dsk_shell_v1_insert_text(m_desktopShell, text.c_str());
  return true;
}

bool ShellWaylandConnection::sendKey(std::uint32_t keysym, bool pressed) {
  if (m_desktopShell == nullptr || dsk_shell_v1_get_version(m_desktopShell) < DSK_SHELL_V1_KEY_SINCE_VERSION) {
    return false;
  }
  dsk_shell_v1_key(m_desktopShell, keysym, pressed ? 1 : 0);
  return true;
}

void ShellWaylandConnection::onShellTextInputState(const TextInputState& state) {
  if (m_textInputStateCallback) {
    m_textInputStateCallback(state);
  }
}

void ShellWaylandConnection::onShellTextInputTapped() {
  if (m_textInputTappedCallback) {
    m_textInputTappedCallback();
  }
}

// Both can arrive in the bind roundtrip, before the application sets its callbacks: they wait until then.
void ShellWaylandConnection::onShellRelock() {
  if (m_relockCallback) {
    m_relockCallback();
  } else {
    m_relockPending = true;
  }
}

void ShellWaylandConnection::onShellRestarted() {
  if (m_restartedCallback) {
    m_restartedCallback();
  } else {
    m_restartedPending = true;
  }
}

void ShellWaylandConnection::setRestartedCallback(std::function<void()> callback) {
  m_restartedCallback = std::move(callback);
  if (m_restartedCallback && std::exchange(m_restartedPending, false)) {
    m_restartedCallback();
  }
}

bool ShellWaylandConnection::freezeFrame(std::uint32_t serial) {
  if (m_desktopShell == nullptr || dsk_shell_v1_get_version(m_desktopShell) < DSK_SHELL_V1_FREEZE_FRAME_SINCE_VERSION) {
    return false;
  }
  dsk_shell_v1_freeze_frame(m_desktopShell, serial);
  return true;
}

void ShellWaylandConnection::thawFrame(std::uint32_t serial) {
  if (m_desktopShell != nullptr && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_THAW_FRAME_SINCE_VERSION) {
    dsk_shell_v1_thaw_frame(m_desktopShell, serial);
  }
}

dsk_still_v1* ShellWaylandConnection::captureStill(bool pointer, bool sharedMemory) {
  if (m_desktopShell == nullptr || dsk_shell_v1_get_version(m_desktopShell) < DSK_SHELL_V1_CAPTURE_STILL_SINCE_VERSION) {
    return nullptr;
  }
  const std::uint32_t options = (pointer ? DSK_SHELL_V1_STILL_OPTION_POINTER : 0U)
      | (sharedMemory ? DSK_SHELL_V1_STILL_OPTION_SHARED_MEMORY : 0U);
  return dsk_shell_v1_capture_still(m_desktopShell, options);
}

bool ShellWaylandConnection::canScrollAreas() const {
  return m_desktopShell != nullptr
      && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_GET_AREA_SCROLLER_SINCE_VERSION;
}

std::unique_ptr<capture::AreaScroller>
ShellWaylandConnection::areaScroller(wl_output* output, int x, int y, std::function<void()> gone) {
  if (!canScrollAreas()) {
    return nullptr;
  }
  return std::make_unique<capture::AreaScroller>(
      dsk_shell_v1_get_area_scroller(m_desktopShell, output, x, y), std::move(gone)
  );
}

std::string ShellWaylandConnection::identifierForExtHandle(ext_foreign_toplevel_handle_v1* handle) const {
  return m_extForeignToplevels.identifierForExtHandle(handle);
}

bool ShellWaylandConnection::peekWindow(const std::string& identifier) {
  if (m_desktopShell == nullptr || dsk_shell_v1_get_version(m_desktopShell) < DSK_SHELL_V1_PEEK_SINCE_VERSION) {
    return false;
  }
  dsk_shell_v1_peek(m_desktopShell, identifier.c_str());
  return true;
}

void ShellWaylandConnection::endPeek() {
  if (m_desktopShell != nullptr && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_END_PEEK_SINCE_VERSION) {
    dsk_shell_v1_end_peek(m_desktopShell);
  }
}

void ShellWaylandConnection::setStickyModifiersCallback(std::function<void()> callback) {
  m_stickyModifiersCallback = std::move(callback);
  if (m_stickyModifiersCallback && m_stickyModifiers.any()) {
    m_stickyModifiersCallback();
  }
}

void ShellWaylandConnection::onStickyModifiers(const StickyModifiers& state) {
  if (state == m_stickyModifiers) {
    return;
  }
  m_stickyModifiers = state;
  if (m_stickyModifiersCallback) {
    m_stickyModifiersCallback();
  }
}

void ShellWaylandConnection::onAccessibilityToggled(std::uint32_t feature, bool enabled) {
  if (m_accessibilityToggled) {
    m_accessibilityToggled(feature, enabled);
  }
}

void ShellWaylandConnection::setHoverClickCallback(std::function<void()> callback) {
  m_hoverClickCallback = std::move(callback);
  if (m_hoverClickCallback && m_hoverClick.enabled) {
    m_hoverClickCallback();
  }
}

void ShellWaylandConnection::onHoverClickState(const HoverClickState& state) {
  m_hoverClick = state;
  if (m_hoverClickCallback) {
    m_hoverClickCallback();
  }
}

void ShellWaylandConnection::pickHoverClick(std::uint32_t choice) {
  if (m_desktopShell != nullptr
      && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_PICK_HOVER_CLICK_SINCE_VERSION) {
    dsk_shell_v1_pick_hover_click(m_desktopShell, choice);
  }
}

void ShellWaylandConnection::setHoverClickPanel(wl_surface* surface) {
  if (m_desktopShell != nullptr
      && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_SET_HOVER_CLICK_PANEL_SINCE_VERSION) {
    dsk_shell_v1_set_hover_click_panel(m_desktopShell, surface);
  }
}

void ShellWaylandConnection::answerLargeText(std::uint32_t serial, bool shown) {
  if (m_desktopShell != nullptr
      && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_LARGE_TEXT_ANSWER_SINCE_VERSION) {
    dsk_shell_v1_large_text_answer(m_desktopShell, serial, shown ? 1 : 0);
  }
}

void ShellWaylandConnection::answerClipboard(std::uint32_t serial, bool allow) {
  if (m_desktopShell != nullptr
      && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_CLIPBOARD_ANSWER_SINCE_VERSION) {
    dsk_shell_v1_clipboard_answer(m_desktopShell, serial, allow ? 1 : 0);
  }
}

void ShellWaylandConnection::setZoomFollowCallback(std::function<void(std::uint32_t sources)> callback) {
  m_zoomFollowCallback = std::move(callback);
  if (m_zoomFollowCallback && m_zoomFollow != 0) {
    m_zoomFollowCallback(m_zoomFollow);
  }
}

void ShellWaylandConnection::onZoomFollow(std::uint32_t sources) {
  m_zoomFollow = sources;
  if (m_zoomFollowCallback) {
    m_zoomFollowCallback(sources);
  }
}

void ShellWaylandConnection::sendZoomRect(
    std::uint32_t source, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height
) {
  if (m_desktopShell != nullptr && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_ZOOM_RECT_SINCE_VERSION) {
    dsk_shell_v1_zoom_rect(m_desktopShell, source, x, y, width, height);
  }
}

bool ShellWaylandConnection::dictateStart() {
  if (m_desktopShell == nullptr || dsk_shell_v1_get_version(m_desktopShell) < DSK_SHELL_V1_DICTATE_START_SINCE_VERSION) {
    return false;
  }
  dsk_shell_v1_dictate_start(m_desktopShell);
  return true;
}

// Only a compositor that took dictate_start gets the other three.
void ShellWaylandConnection::dictatePreedit(const std::string& text) {
  if (m_desktopShell != nullptr && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_DICTATE_PREEDIT_SINCE_VERSION) {
    dsk_shell_v1_dictate_preedit(m_desktopShell, text.c_str());
  }
}

void ShellWaylandConnection::dictateCommit(const std::string& text) {
  if (m_desktopShell != nullptr && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_DICTATE_COMMIT_SINCE_VERSION) {
    dsk_shell_v1_dictate_commit(m_desktopShell, text.c_str());
  }
}

void ShellWaylandConnection::dictateEnd() {
  if (m_desktopShell != nullptr && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_DICTATE_END_SINCE_VERSION) {
    dsk_shell_v1_dictate_end(m_desktopShell);
  }
}

void ShellWaylandConnection::setFrameFrozenCallback(std::function<void(std::uint32_t serial)> callback) {
  m_frameFrozenCallback = std::move(callback);
}

void ShellWaylandConnection::onShellFrameFrozen(std::uint32_t serial) {
  if (m_frameFrozenCallback) {
    m_frameFrozenCallback(serial);
  }
}

void ShellWaylandConnection::onShellRecovered() {
  if (m_recoveredCallback) {
    m_recoveredCallback();
  }
}

void ShellWaylandConnection::onShellAction(const std::string& command, std::uint32_t grant) {
  if (m_shellActionCallback) {
    m_shellActionCallback(command, grant);
  } else if (grant == 0 && m_earlyShellActions.size() < kEarlyShellActions) {
    m_earlyShellActions.push_back(command);
  }
}

void ShellWaylandConnection::nameActivationToken(std::uint32_t grant, const std::string& token) {
  if (grant != 0
      && !token.empty()
      && m_desktopShell != nullptr
      && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_NAME_TOKEN_SINCE_VERSION) {
    dsk_shell_v1_name_token(m_desktopShell, grant, token.c_str());
  }
}

void ShellWaylandConnection::registerSettings(wl_surface* surface) {
  if (surface && m_desktopShell && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_REGISTER_SETTINGS_SINCE_VERSION) {
    dsk_shell_v1_register_settings(m_desktopShell, surface);
  }
}

void ShellWaylandConnection::onSettingsShortcut(std::uint32_t serial) {
  if (m_desktopShell && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_PRESENT_SETTINGS_SINCE_VERSION) {
    dsk_shell_v1_present_settings(m_desktopShell, serial, m_settingsShortcut ? m_settingsShortcut() : nullptr);
  }
}

void ShellWaylandConnection::registerActivity(wl_surface* surface) {
  if (surface && m_desktopShell && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_REGISTER_ACTIVITY_SINCE_VERSION) {
    dsk_shell_v1_register_activity(m_desktopShell, surface);
  }
}

void ShellWaylandConnection::onActivityShortcut(std::uint32_t serial) {
  if (m_desktopShell && dsk_shell_v1_get_version(m_desktopShell) >= DSK_SHELL_V1_PRESENT_ACTIVITY_SINCE_VERSION) {
    dsk_shell_v1_present_activity(m_desktopShell, serial, m_activityShortcut ? m_activityShortcut() : nullptr);
  }
}

void ShellWaylandConnection::onShellBell(const std::string& appId) {
  if (m_shellBellCallback) {
    m_shellBellCallback(appId);
  }
}

void ShellWaylandConnection::onCompositorLockKeys(const WaylandSeat::LockKeysState& state) {
  m_compositorLockKeys = state;
  m_hasCompositorLockKeys = true;
  if (m_compositorLockKeysCallback) {
    m_compositorLockKeysCallback();
  }
}

void ShellWaylandConnection::setClipboardService(ClipboardService* clipboardService) {
  m_clipboardService = clipboardService;
  bindClipboardService();
}

void ShellWaylandConnection::setVirtualKeyboardService(VirtualKeyboardService* virtualKeyboardService) {
  m_virtualKeyboardService = virtualKeyboardService;
  bindVirtualKeyboardService();
}

bool ShellWaylandConnection::setOutputsPower(bool on) {
  if (m_outputPowerManager == nullptr) {
    return false;
  }
  const auto mode = on ? ZWLR_OUTPUT_POWER_V1_MODE_ON : ZWLR_OUTPUT_POWER_V1_MODE_OFF;
  for (const WaylandOutput& output : outputs()) {
    zwlr_output_power_v1* power = zwlr_output_power_manager_v1_get_output_power(m_outputPowerManager, output.output);
    zwlr_output_power_v1_set_mode(power, mode);
    zwlr_output_power_v1_destroy(power);
  }
  wl_display_flush(display());
  return true;
}

std::optional<ActiveToplevel> ShellWaylandConnection::activeToplevel() const { return m_toplevelsHandler.current(); }

std::optional<ActiveToplevel> ShellWaylandConnection::matchToplevelByTitleAndAppId(
    std::string_view title, std::string_view appId, wl_output* preferredOutput
) const {
  return m_toplevelsHandler.matchByTitleAndAppId(title, appId, preferredOutput);
}

wl_output* ShellWaylandConnection::activeToplevelOutput() const { return m_toplevelsHandler.currentOutput(); }

bool ShellWaylandConnection::hasFullscreenToplevel(wl_output* output) const {
  return m_toplevelsHandler.anyFullscreen(output);
}

std::optional<std::string> ShellWaylandConnection::fullscreenAppId() const {
  return m_toplevelsHandler.fullscreenAppId();
}

std::vector<std::string> ShellWaylandConnection::runningAppIds(wl_output* outputFilter) const {
  return m_toplevelsHandler.allAppIds(outputFilter);
}

std::vector<ToplevelInfo> ShellWaylandConnection::windowsForApp(
    const std::string& idLower, const std::string& wmClassLower, wl_output* outputFilter
) const {
  return m_toplevelsHandler.windowsForApp(idLower, wmClassLower, outputFilter);
}

std::vector<ToplevelInfo> ShellWaylandConnection::windowsWithoutAppId(wl_output* outputFilter) const {
  return m_toplevelsHandler.windowsWithoutAppId(outputFilter);
}

std::vector<ToplevelInfo>
ShellWaylandConnection::extWindowsForApp(const std::string& idLower, const std::string& wmClassLower) const {
  if (!m_extForeignToplevels.isBound()) {
    return {};
  }
  return m_extForeignToplevels.windowsForApp(idLower, wmClassLower);
}

std::vector<ToplevelInfo> ShellWaylandConnection::extWindowsWithoutAppId() const {
  return m_extForeignToplevels.isBound() ? m_extForeignToplevels.windowsWithoutAppId() : std::vector<ToplevelInfo>{};
}

ext_foreign_toplevel_handle_v1* ShellWaylandConnection::extHandleForIdentifier(std::string_view identifier) const {
  return m_extForeignToplevels.isBound() ? m_extForeignToplevels.extHandleForIdentifier(identifier) : nullptr;
}

bool ShellWaylandConnection::containsWlrToplevelHandle(zwlr_foreign_toplevel_handle_v1* handle) const {
  return m_toplevelsHandler.containsWlrHandle(handle);
}

void ShellWaylandConnection::activateToplevel(zwlr_foreign_toplevel_handle_v1* handle) {
  m_toplevelsHandler.activateHandle(handle, seat());
}

bool ShellWaylandConnection::minimizeToplevel(zwlr_foreign_toplevel_handle_v1* handle) {
  return m_toplevelsHandler.minimizeHandle(handle);
}

std::optional<bool> ShellWaylandConnection::toplevelMinimized(zwlr_foreign_toplevel_handle_v1* handle) const {
  return m_toplevelsHandler.minimized(handle);
}

void ShellWaylandConnection::closeToplevel(zwlr_foreign_toplevel_handle_v1* handle) {
  m_toplevelsHandler.closeHandle(handle);
}

bool ShellWaylandConnection::bindExtensionGlobal(
    wl_registry* registry, std::uint32_t name, std::string_view interfaceName, std::uint32_t version
) {
  // A screencopy connection binds only wl_shm and wl_output (base) and the screencopy manager.
  if (purpose() == Purpose::Screencopy && interfaceName != zwlr_screencopy_manager_v1_interface.name) {
    return false;
  }

  if (interfaceName == ext_workspace_manager_v1_interface.name) {
    m_hasExtWorkspaceGlobal = true;
    auto* manager = bindAs<ext_workspace_manager_v1>(
        registry, name, ext_workspace_manager_v1_interface, std::min(version, kExtWorkspaceManagerVersion)
    );
    if (m_extWorkspaceManagerCallback) {
      m_extWorkspaceManagerCallback(manager);
    } else {
      ext_workspace_manager_v1_destroy(manager);
    }
    return true;
  }

  if (interfaceName == zwlr_foreign_toplevel_manager_v1_interface.name) {
    m_hasForeignToplevelManagerGlobal = true;
    m_toplevelsHandler.bind(bindAs<zwlr_foreign_toplevel_manager_v1>(
        registry, name, zwlr_foreign_toplevel_manager_v1_interface, std::min(version, kWlrForeignToplevelManagerVersion)
    ));
    return true;
  }

  if (interfaceName == ext_foreign_toplevel_list_v1_interface.name) {
    // ext handles carry the exact identifier joined with Andromeda IPC window ids and are the source for toplevel
    // image capture. Keep the wlr manager bound as well because other shell features still consume its richer state.
    if (!wayland_protocol_policy::shouldBindExtForeignToplevelList(compositors::detect())) {
      return true;
    }
    m_hasExtForeignToplevelListGlobal = true;
    m_extForeignToplevels.bind(
        bindAs<ext_foreign_toplevel_list_v1>(
            registry, name, ext_foreign_toplevel_list_v1_interface, std::min(version, kExtForeignToplevelListVersion)
        ),
        display()
    );
    return true;
  }

  if (interfaceName == ext_session_lock_manager_v1_interface.name) {
    m_sessionLockManager = bindAs<ext_session_lock_manager_v1>(
        registry, name, ext_session_lock_manager_v1_interface, std::min(version, kExtSessionLockManagerVersion)
    );
    return true;
  }

  if (interfaceName == ext_data_control_manager_v1_interface.name) {
    if (m_dataControlManager != nullptr && m_dataControlOps != extDataControlOps()) {
      m_dataControlOps->destroyManager(m_dataControlManager);
      m_dataControlManager = nullptr;
    }
    if (m_dataControlManager == nullptr) {
      m_dataControlManager = extDataControlOps()->bindManager(registry, name, version);
      m_dataControlOps = extDataControlOps();
      bindClipboardService();
    }
    return true;
  }

  if (interfaceName == zwlr_data_control_manager_v1_interface.name) {
    if (m_dataControlManager == nullptr) {
      m_dataControlManager = wlrDataControlOps()->bindManager(registry, name, version);
      m_dataControlOps = wlrDataControlOps();
      bindClipboardService();
    }
    return true;
  }

  if (interfaceName == zwp_virtual_keyboard_manager_v1_interface.name) {
    m_virtualKeyboardManager = bindAs<zwp_virtual_keyboard_manager_v1>(
        registry, name, zwp_virtual_keyboard_manager_v1_interface, std::min(version, kVirtualKeyboardManagerVersion)
    );
    bindVirtualKeyboardService();
    return true;
  }

  if (interfaceName == zwlr_gamma_control_manager_v1_interface.name) {
    m_gammaControlManager = bindAs<zwlr_gamma_control_manager_v1>(
        registry, name, zwlr_gamma_control_manager_v1_interface, std::min(version, kGammaControlManagerVersion)
    );
    return true;
  }

  if (interfaceName == dsk_shell_v1_interface.name) {
    m_desktopShell =
        bindAs<dsk_shell_v1>(registry, name, dsk_shell_v1_interface, std::min(version, kDesktopShellVersion));
    dsk_shell_v1_add_listener(m_desktopShell, &kShellListener, this);
    sendTextInputTaps();
    if (m_onScreenKeyboardRoom) {
      sendOnScreenKeyboardRoom();
    }
    // A new shell object knows of no keyboard.
    if (m_onScreenKeyboard.surface != nullptr) {
      sendOnScreenKeyboard();
    }
    return true;
  }

  if (interfaceName == zwlr_output_power_manager_v1_interface.name) {
    m_outputPowerManager =
        bindAs<zwlr_output_power_manager_v1>(registry, name, zwlr_output_power_manager_v1_interface, 1);
    return true;
  }

  if (interfaceName == zwlr_screencopy_manager_v1_interface.name) {
    m_screencopyManager = bindAs<zwlr_screencopy_manager_v1>(
        registry, name, zwlr_screencopy_manager_v1_interface, std::min(version, kScreencopyManagerVersion)
    );
    return true;
  }

  if (interfaceName == ext_image_copy_capture_manager_v1_interface.name) {
    m_imageCopyCaptureManager = bindAs<ext_image_copy_capture_manager_v1>(
        registry, name, ext_image_copy_capture_manager_v1_interface, std::min(version, kImageCopyCaptureManagerVersion)
    );
    return true;
  }

  if (interfaceName == ext_output_image_capture_source_manager_v1_interface.name) {
    m_outputImageCaptureSourceManager = bindAs<ext_output_image_capture_source_manager_v1>(
        registry, name, ext_output_image_capture_source_manager_v1_interface,
        std::min(version, kOutputImageCaptureSourceManagerVersion)
    );
    return true;
  }

  if (interfaceName == ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) {
    m_foreignToplevelImageCaptureSourceManager = bindAs<ext_foreign_toplevel_image_capture_source_manager_v1>(
        registry, name, ext_foreign_toplevel_image_capture_source_manager_v1_interface,
        std::min(version, kForeignToplevelImageCaptureSourceManagerVersion)
    );
    return true;
  }

  if (interfaceName == andromeda_toplevel_thumbnail_manager_v1_interface.name) {
    m_toplevelThumbnailManager = bindAs<andromeda_toplevel_thumbnail_manager_v1>(
        registry, name, andromeda_toplevel_thumbnail_manager_v1_interface,
        std::min(version, kToplevelThumbnailManagerVersion)
    );
    return true;
  }

  if (interfaceName == "dsk_output_manager_v1") {
    m_desktopOutputGlobalName = name;
    m_desktopOutputGlobalVersion = std::min(version, 1U);
    return true;
  }

  if (interfaceName == "dsk_settings_manager_v1") {
    m_desktopSettingsGlobalName = name;
    m_desktopSettingsGlobalVersion = std::min(version, 3U);
    return true;
  }

  return false;
}

void ShellWaylandConnection::onSeatBound() { bindClipboardService(); }

void ShellWaylandConnection::bindClipboardService() {
  if (m_clipboardService == nullptr || m_dataControlManager == nullptr || m_dataControlOps == nullptr
      || seat() == nullptr) {
    return;
  }
  m_clipboardService->bind(m_dataControlManager, m_dataControlOps, seat());
}

void ShellWaylandConnection::bindVirtualKeyboardService() {
  if (m_virtualKeyboardService == nullptr || m_virtualKeyboardManager == nullptr || seat() == nullptr) {
    return;
  }
  m_virtualKeyboardService->bind(m_virtualKeyboardManager, seat());
}

void ShellWaylandConnection::cleanupExtensions() {
  if (m_clipboardService != nullptr) {
    m_clipboardService->cleanup();
  }
  if (m_virtualKeyboardService != nullptr) {
    m_virtualKeyboardService->cleanup();
  }
  m_toplevelsHandler.cleanup();
  m_extForeignToplevels.cleanup();

  const auto destroy = [](auto*& proxy, auto destroyFn) {
    if (proxy != nullptr) {
      destroyFn(proxy);
      proxy = nullptr;
    }
  };
  destroy(m_sessionLockManager, ext_session_lock_manager_v1_destroy);
  destroy(m_gammaControlManager, zwlr_gamma_control_manager_v1_destroy);
  destroy(m_outputPowerManager, zwlr_output_power_manager_v1_destroy);
  for (WaylandGlobalShortcutsSession* session : m_globalShortcutsSessions) {
    session->detach();
  }
  destroy(m_desktopShell, dsk_shell_v1_destroy);
  destroy(m_screencopyManager, zwlr_screencopy_manager_v1_destroy);
  destroy(m_imageCopyCaptureManager, ext_image_copy_capture_manager_v1_destroy);
  destroy(m_outputImageCaptureSourceManager, ext_output_image_capture_source_manager_v1_destroy);
  destroy(m_foreignToplevelImageCaptureSourceManager, ext_foreign_toplevel_image_capture_source_manager_v1_destroy);
  destroy(m_toplevelThumbnailManager, andromeda_toplevel_thumbnail_manager_v1_destroy);
  destroy(m_virtualKeyboardManager, zwp_virtual_keyboard_manager_v1_destroy);
  if (m_dataControlManager != nullptr && m_dataControlOps != nullptr) {
    m_dataControlOps->destroyManager(m_dataControlManager);
    m_dataControlManager = nullptr;
    m_dataControlOps = nullptr;
  }

  m_hasExtWorkspaceGlobal = false;
  m_hasForeignToplevelManagerGlobal = false;
  m_extWorkspaceManagerCallback = nullptr;
}

void ShellWaylandConnection::logExtensionSummary() const {
  kLog.info(
      "shell globals ext-workspace={} session-lock={} gamma-control={}", hasExtWorkspaceManager() ? "yes" : "no",
      hasSessionLockManager() ? "yes" : "no", hasGammaControl() ? "yes" : "no"
  );
}
