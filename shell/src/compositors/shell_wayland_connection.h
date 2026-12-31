#pragma once

#include "compositors/area_scroller.h"
#include "compositors/ext_foreign_toplevels.h"
#include "compositors/wayland_toplevels.h"
#include "dbus/portal/global_shortcuts_backend.h"
#include "wayland/wayland_connection.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct andromeda_toplevel_thumbnail_manager_v1;
struct ext_foreign_toplevel_image_capture_source_manager_v1;
struct ext_image_copy_capture_manager_v1;
struct ext_output_image_capture_source_manager_v1;
struct ext_session_lock_manager_v1;
struct ext_workspace_manager_v1;
struct dsk_shell_v1;
struct dsk_still_v1;
struct wl_surface;
struct zwlr_foreign_toplevel_handle_v1;
struct zwlr_gamma_control_manager_v1;
struct zwlr_output_power_manager_v1;
struct zwlr_screencopy_manager_v1;
struct zwp_virtual_keyboard_manager_v1;
class ClipboardService;
struct DataControlOps;
class VirtualKeyboardService;
class WaylandGlobalShortcutsSession;

// The shell's Wayland connection: the toolkit connection plus desktop-shell protocols (workspaces, toplevel
// lists, session lock, clipboard, capture, gamma, output power, dsk_shell_v1).
class ShellWaylandConnection : public WaylandConnection, public GlobalShortcutsBackend {
public:
  explicit ShellWaylandConnection(Purpose purpose = Purpose::Shell);
  ~ShellWaylandConnection() override;

  void setWorkspaceManagerCallbacks(std::function<void(ext_workspace_manager_v1*)> extWorkspace);
  void setToplevelChangeCallback(ChangeCallback callback);
  // A toplevel changed only its title; `active` = the focused one (always true when only ext toplevels report it).
  void setToplevelTitleCallback(std::function<void(bool active)> callback);
  // dsk_shell_v1: keybind actions, lock-key state, and system bells from the compositor. grant is nonzero when the
  // user's own input ran the command (version 8 user_action); nameActivationToken hands it back with the token the
  // command made. What the compositor itself sent before (its configuration problems, a plain start) comes at once.
  void setShellActionCallback(std::function<void(const std::string& command, std::uint32_t grant)> callback);
  void nameActivationToken(std::uint32_t grant, const std::string& token);
  void registerSettings(wl_surface* surface);
  void setSettingsShortcutCallback(std::function<wl_surface*()> callback) {
    m_settingsShortcut = std::move(callback);
  }
  void onSettingsShortcut(std::uint32_t serial);
  void registerActivity(wl_surface* surface);
  void setActivityShortcutCallback(std::function<wl_surface*()> callback) {
    m_activityShortcut = std::move(callback);
  }
  void onActivityShortcut(std::uint32_t serial);
  void setShellBellCallback(std::function<void(const std::string& appId)> callback);
  // nullptr unless the compositor serves dsk_shell_v1 version 5.
  std::unique_ptr<GlobalShortcutsSession> open(const std::string& appId, GlobalShortcutsEvents events) override;
  void setCompositorLockKeysCallback(ChangeCallback callback);
  // dsk_shell_v1 version 3. Each request returns false on a compositor that bound a lower version.
  struct TextInputState {
    bool enabled = false;
    std::uint32_t purpose = 0;
    std::uint32_t hint = 0;
    int x = 0; // cursor rectangle in output coordinates
    int y = 0;
    int width = 0;
    int height = 0;
  };
  void setTextInputStateCallback(std::function<void(const TextInputState& state)> callback);
  // Asks for the TextInputState of every focused field while the on-screen keyboard is open.
  void followTextInput(bool follow);
  // A tap on a text field, of a kind setTextInputTaps asked for; its TextInputState came before.
  void setTextInputTappedCallback(ChangeCallback callback);
  // dsk_shell_v1 version 17: which taps send that (dsk_shell_v1.text_input_tap), and the on-screen keyboard's surface
  // with its case in surface coordinates, nullptr once it closed. Both are sent again to a newly bound shell object.
  void setTextInputTaps(std::uint32_t kinds);
  void setOnScreenKeyboard(wl_surface* surface, int x, int y, int width, int height);
  // dsk_shell_v1 version 21: windows make room around that case, wherever it was when it was last sent.
  [[nodiscard]] bool hasOnScreenKeyboardRoom() const;
  void setOnScreenKeyboardRoom(bool around);
  void setRelockCallback(std::function<void()> callback);
  void setRecoveredCallback(std::function<void()> callback);
  void setRestartedCallback(std::function<void()> callback);
  bool sendAppActivity(std::uint32_t pid, std::uint32_t flags);
  // dsk_shell_v1 version 6: the compositor's sleep hold may end without a lock.
  bool sendSleepReady();
  // dsk_shell_v1 version 7: freezeFrame returns false on an older compositor (no frame_frozen comes).
  bool freezeFrame(std::uint32_t serial);
  void thawFrame(std::uint32_t serial);
  // dsk_shell_v1 version 13: shows the window alone over the desktop until endPeek; repeat to show several. False on an
  // older compositor.
  bool peekWindow(const std::string& identifier);
  void endPeek();
  // dsk_shell_v1 version 18: holds every screen and hands over its picture, `pointer` with the cursor, as shared memory
  // when `sharedMemory` and else as dmabufs. The caller owns the object; null on an older compositor.
  [[nodiscard]] dsk_still_v1* captureStill(bool pointer, bool sharedMemory);
  // dsk_shell_v1 version 19: wheel steps to the window under a point of `output`, in its logical coordinates. Null on
  // an older compositor.
  [[nodiscard]] bool canScrollAreas() const;
  std::unique_ptr<capture::AreaScroller> areaScroller(wl_output* output, int x, int y, std::function<void()> gone);
  void setFrameFrozenCallback(std::function<void(std::uint32_t serial)> callback);
  // dsk_shell_v1 version 16: keyboard help. The modifier masks are dsk_shell_v1.accessibility_modifier.
  struct StickyModifiers {
    std::uint32_t latched = 0;
    std::uint32_t locked = 0;
    [[nodiscard]] bool any() const noexcept { return (latched | locked) != 0; }
    bool operator==(const StickyModifiers&) const = default;
  };
  // Runs at once when a modifier already sticks.
  void setStickyModifiersCallback(std::function<void()> callback);
  [[nodiscard]] const StickyModifiers& stickyModifiers() const noexcept { return m_stickyModifiers; }
  void onStickyModifiers(const StickyModifiers& state);
  // A key gesture turned `feature` (a dsk_shell_v1.accessibility_feature) on or off.
  void setAccessibilityToggledCallback(std::function<void(std::uint32_t feature, bool enabled)> callback) {
    m_accessibilityToggled = std::move(callback);
  }
  void onAccessibilityToggled(std::uint32_t feature, bool enabled);
  // dsk_shell_v1 version 16: hover to click. `action` is a dsk_shell_v1.hover_click_choice.
  struct HoverClickState {
    bool enabled = false;
    std::uint32_t action = 0;
    bool sticky = false;
    bool paused = false;
  };
  // Runs at once when the compositor already said the feature is on.
  void setHoverClickCallback(std::function<void()> callback);
  [[nodiscard]] const HoverClickState& hoverClick() const noexcept { return m_hoverClick; }
  void onHoverClickState(const HoverClickState& state);
  void pickHoverClick(std::uint32_t choice);
  void setHoverClickPanel(wl_surface* surface);
  // dsk_shell_v1 version 17: large text under the pointer.
  struct LargeTextRequest {
    std::uint32_t serial = 0;
    std::uint32_t pid = 0;
    std::string title; // of the window under the pointer, empty for a layer surface
    std::int32_t x = 0; // in the window geometry
    std::int32_t y = 0;
    std::string output;
    std::int32_t outputX = 0;
    std::int32_t outputY = 0;
  };
  void setLargeTextCallbacks(std::function<void(const LargeTextRequest&)> show, std::function<void()> end) {
    m_largeText = std::move(show);
    m_largeTextEnd = std::move(end);
  }
  void onLargeText(const LargeTextRequest& request) { if (m_largeText) m_largeText(request); }
  void onLargeTextEnd() { if (m_largeTextEnd) m_largeTextEnd(); }
  void answerLargeText(std::uint32_t serial, bool shown);
  // dsk_shell_v1 version 20: a program in the background tried to copy, and its copy waits for answerClipboard.
  void setClipboardBlockedCallbacks(
      std::function<void(std::uint32_t serial, const std::string& app)> blocked,
      std::function<void(std::uint32_t serial)> end
  ) {
    m_clipboardBlocked = std::move(blocked);
    m_clipboardBlockedEnd = std::move(end);
  }
  void onClipboardBlocked(std::uint32_t serial, const std::string& app) {
    if (m_clipboardBlocked) m_clipboardBlocked(serial, app);
  }
  void onClipboardBlockedEnd(std::uint32_t serial) { if (m_clipboardBlockedEnd) m_clipboardBlockedEnd(serial); }
  void answerClipboard(std::uint32_t serial, bool allow);
  // dsk_shell_v1 version 16: what the screen magnifier wants reported, as dsk_shell_v1.zoom_source bits. The
  // callback runs at once when it already wants something.
  void setZoomFollowCallback(std::function<void(std::uint32_t sources)> callback);
  void onZoomFollow(std::uint32_t sources);
  void sendZoomRect(std::uint32_t source, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height);
  // dsk_shell_v1 version 17: words for the focused text field, at most 4000 bytes a request. The callback gets each
  // dictation_state (a dsk_shell_v1.dictation value). dictateStart returns false on an older compositor.
  void setDictationCallback(std::function<void(std::uint32_t state)> callback) { m_dictation = std::move(callback); }
  void onDictationState(std::uint32_t state) {
    if (m_dictation) {
      m_dictation(state);
    }
  }
  bool dictateStart();
  void dictatePreedit(const std::string& text);
  void dictateCommit(const std::string& text);
  void dictateEnd();
  struct ShelfDrag {
    std::uint32_t id = 0;
    std::string output;
    bool right = false;
    bool own = false;
    bool ended = false;
    bool dropped = false;
    bool alt = false;
  };
  void setShelfDragCallback(std::function<void(const ShelfDrag&)> callback) { m_shelfDrag = std::move(callback); }
  void onShelfDrag(const ShelfDrag& event) { if (m_shelfDrag) m_shelfDrag(event); }
  void onShellFrameFrozen(std::uint32_t serial);
  bool insertText(const std::string& text);
  bool sendKey(std::uint32_t keysym, bool pressed);
  void onShellTextInputState(const TextInputState& state);
  void onShellTextInputTapped();
  void onShellRelock();
  void onShellRecovered();
  void onShellRestarted();
  [[nodiscard]] bool hasCompositorLockKeys() const noexcept { return m_hasCompositorLockKeys; }
  [[nodiscard]] WaylandSeat::LockKeysState compositorLockKeys() const noexcept { return m_compositorLockKeys; }
  void onShellAction(const std::string& command, std::uint32_t grant);
  void onShellBell(const std::string& appId);
  void onCompositorLockKeys(const WaylandSeat::LockKeysState& state);
  void setClipboardService(ClipboardService* clipboardService);
  void setVirtualKeyboardService(VirtualKeyboardService* virtualKeyboardService);

  [[nodiscard]] bool hasExtWorkspaceManager() const noexcept { return m_hasExtWorkspaceGlobal; }
  [[nodiscard]] bool hasForeignToplevelManager() const noexcept { return m_hasForeignToplevelManagerGlobal; }
  [[nodiscard]] bool hasExtForeignToplevelList() const noexcept { return m_hasExtForeignToplevelListGlobal; }
  [[nodiscard]] bool hasSessionLockManager() const noexcept { return m_sessionLockManager != nullptr; }
  [[nodiscard]] bool hasGammaControl() const noexcept { return m_gammaControlManager != nullptr; }
  [[nodiscard]] bool hasScreencopy() const noexcept { return m_screencopyManager != nullptr; }
  [[nodiscard]] zwlr_screencopy_manager_v1* screencopyManager() const noexcept { return m_screencopyManager; }
  [[nodiscard]] ext_image_copy_capture_manager_v1* imageCopyCaptureManager() const noexcept {
    return m_imageCopyCaptureManager;
  }
  [[nodiscard]] ext_output_image_capture_source_manager_v1* outputImageCaptureSourceManager() const noexcept {
    return m_outputImageCaptureSourceManager;
  }
  [[nodiscard]] ext_foreign_toplevel_image_capture_source_manager_v1*
  foreignToplevelImageCaptureSourceManager() const noexcept {
    return m_foreignToplevelImageCaptureSourceManager;
  }
  // Andromeda's bounded window capture source; null on other compositors.
  [[nodiscard]] andromeda_toplevel_thumbnail_manager_v1* toplevelThumbnailManager() const noexcept {
    return m_toplevelThumbnailManager;
  }
  [[nodiscard]] zwlr_gamma_control_manager_v1* gammaControlManager() const noexcept { return m_gammaControlManager; }
  // Powers every output on or off through wlr-output-power-management. False when the compositor lacks it.
  bool setOutputsPower(bool on);
  [[nodiscard]] zwp_virtual_keyboard_manager_v1* virtualKeyboardManager() const noexcept {
    return m_virtualKeyboardManager;
  }
  [[nodiscard]] ext_session_lock_manager_v1* sessionLockManager() const noexcept { return m_sessionLockManager; }
  /// Registry name and version of the desktop fork's dsk_output_manager_v1, 0 when the compositor lacks it.
  [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> desktopOutputGlobal() const noexcept {
    return {m_desktopOutputGlobalName, m_desktopOutputGlobalVersion};
  }
  /// Registry name and version of the desktop fork's dsk_settings_manager_v1, 0 when the compositor lacks it.
  [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> desktopSettingsGlobal() const noexcept {
    return {m_desktopSettingsGlobalName, m_desktopSettingsGlobalVersion};
  }

  [[nodiscard]] std::optional<ActiveToplevel> activeToplevel() const;
  [[nodiscard]] std::optional<ActiveToplevel>
  matchToplevelByTitleAndAppId(std::string_view title, std::string_view appId, wl_output* preferredOutput) const;
  [[nodiscard]] wl_output* activeToplevelOutput() const;
  [[nodiscard]] bool hasFullscreenToplevel(wl_output* output = nullptr) const;
  [[nodiscard]] std::optional<std::string> fullscreenAppId() const;
  [[nodiscard]] std::vector<std::string> runningAppIds(wl_output* outputFilter = nullptr) const;
  [[nodiscard]] std::vector<ToplevelInfo>
  windowsForApp(const std::string& idLower, const std::string& wmClassLower, wl_output* outputFilter = nullptr) const;
  [[nodiscard]] std::vector<ToplevelInfo> windowsWithoutAppId(wl_output* outputFilter = nullptr) const;
  [[nodiscard]] std::vector<ToplevelInfo>
  extWindowsForApp(const std::string& idLower, const std::string& wmClassLower) const;
  [[nodiscard]] std::vector<ToplevelInfo> extWindowsWithoutAppId() const;
  [[nodiscard]] ext_foreign_toplevel_handle_v1* extHandleForIdentifier(std::string_view identifier) const;
  [[nodiscard]] std::string identifierForExtHandle(ext_foreign_toplevel_handle_v1* handle) const;
  [[nodiscard]] bool containsWlrToplevelHandle(zwlr_foreign_toplevel_handle_v1* handle) const;
  template <typename Fn> void visitExtToplevelHandles(Fn&& fn) const {
    m_extForeignToplevels.visitExtHandles(std::forward<Fn>(fn));
  }
  void activateToplevel(zwlr_foreign_toplevel_handle_v1* handle);
  [[nodiscard]] bool minimizeToplevel(zwlr_foreign_toplevel_handle_v1* handle);
  [[nodiscard]] std::optional<bool> toplevelMinimized(zwlr_foreign_toplevel_handle_v1* handle) const;
  void closeToplevel(zwlr_foreign_toplevel_handle_v1* handle);
  template <typename Fn> void visitWlrToplevelHandles(Fn&& fn) const {
    m_toplevelsHandler.visitWlrHandles(std::forward<Fn>(fn));
  }
  template <typename Fn> void visitWlrToplevels(Fn&& fn) const {
    m_toplevelsHandler.visitWlrToplevels(std::forward<Fn>(fn));
  }

protected:
  bool bindExtensionGlobal(
      wl_registry* registry, std::uint32_t name, std::string_view interface, std::uint32_t version
  ) override;
  void onSeatBound() override;
  void cleanupExtensions() override;
  void logExtensionSummary() const override;

private:
  void bindClipboardService();
  void bindVirtualKeyboardService();
  void sendTextInputTaps();
  void sendOnScreenKeyboard();
  void sendOnScreenKeyboardRoom();

  // What the compositor was told of the on-screen keyboard.
  struct OnScreenKeyboard {
    wl_surface* surface = nullptr;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
  };
  OnScreenKeyboard m_onScreenKeyboard;
  bool m_onScreenKeyboardRoom = false;
  std::optional<std::uint32_t> m_textInputTaps;

  ext_session_lock_manager_v1* m_sessionLockManager = nullptr;
  zwlr_gamma_control_manager_v1* m_gammaControlManager = nullptr;
  zwlr_output_power_manager_v1* m_outputPowerManager = nullptr;
  friend class WaylandGlobalShortcutsSession;

  std::function<void(const ShelfDrag&)> m_shelfDrag;
  dsk_shell_v1* m_desktopShell = nullptr;
  std::vector<WaylandGlobalShortcutsSession*> m_globalShortcutsSessions;
  std::function<void(const std::string&, std::uint32_t)> m_shellActionCallback;
  // A process that takes no actions (the lock screen) never empties it.
  static constexpr std::size_t kEarlyShellActions = 8;
  std::vector<std::string> m_earlyShellActions;
  std::function<wl_surface*()> m_settingsShortcut;
  std::function<wl_surface*()> m_activityShortcut;
  std::function<void(const std::string&)> m_shellBellCallback;
  std::function<void(const TextInputState&)> m_textInputStateCallback;
  ChangeCallback m_textInputTappedCallback;
  std::function<void()> m_relockCallback;
  std::function<void()> m_recoveredCallback;
  std::function<void(std::uint32_t serial)> m_frameFrozenCallback;
  std::function<void()> m_restartedCallback;
  std::function<void()> m_hoverClickCallback;
  HoverClickState m_hoverClick;
  std::function<void()> m_stickyModifiersCallback;
  StickyModifiers m_stickyModifiers;
  std::function<void(std::uint32_t, bool)> m_accessibilityToggled;
  std::function<void(std::uint32_t)> m_dictation;
  std::function<void(std::uint32_t)> m_zoomFollowCallback;
  std::uint32_t m_zoomFollow = 0;
  std::function<void(const LargeTextRequest&)> m_largeText;
  std::function<void()> m_largeTextEnd;
  std::function<void(std::uint32_t, const std::string&)> m_clipboardBlocked;
  std::function<void(std::uint32_t)> m_clipboardBlockedEnd;
  bool m_relockPending = false;
  bool m_restartedPending = false;
  ChangeCallback m_compositorLockKeysCallback;
  WaylandSeat::LockKeysState m_compositorLockKeys;
  bool m_hasCompositorLockKeys = false;
  zwlr_screencopy_manager_v1* m_screencopyManager = nullptr;
  ext_image_copy_capture_manager_v1* m_imageCopyCaptureManager = nullptr;
  ext_output_image_capture_source_manager_v1* m_outputImageCaptureSourceManager = nullptr;
  ext_foreign_toplevel_image_capture_source_manager_v1* m_foreignToplevelImageCaptureSourceManager = nullptr;
  andromeda_toplevel_thumbnail_manager_v1* m_toplevelThumbnailManager = nullptr;
  std::uint32_t m_desktopOutputGlobalName = 0;
  std::uint32_t m_desktopOutputGlobalVersion = 0;
  std::uint32_t m_desktopSettingsGlobalName = 0;
  std::uint32_t m_desktopSettingsGlobalVersion = 0;
  void* m_dataControlManager = nullptr;
  const DataControlOps* m_dataControlOps = nullptr;
  zwp_virtual_keyboard_manager_v1* m_virtualKeyboardManager = nullptr;
  ClipboardService* m_clipboardService = nullptr;
  VirtualKeyboardService* m_virtualKeyboardService = nullptr;
  bool m_hasExtWorkspaceGlobal = false;
  bool m_hasForeignToplevelManagerGlobal = false;
  bool m_hasExtForeignToplevelListGlobal = false;
  std::function<void(ext_workspace_manager_v1*)> m_extWorkspaceManagerCallback;

  WaylandToplevels m_toplevelsHandler;
  WaylandExtForeignToplevels m_extForeignToplevels;
};
