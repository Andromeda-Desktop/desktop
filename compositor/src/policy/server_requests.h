#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <utility>
#include <vector>

struct wl_client;
struct wlr_ext_image_capture_source_v1;
struct wlr_input_device;
struct wlr_tablet;
struct wlr_tablet_v2_tablet;

namespace andromeda {

  namespace ov {
    class AppIcons;
  }

  class AssistPointer;
  class HintRect;
  class Output;
  class SessionLock;
  class View;
  class Workspace;
  enum class KeybindAction;
  struct ConfigReloadResult;
  struct InputDeviceInfo;
  struct Keybind;

  // What the parts above the model ask that only Server can do, because it orders many other parts.
  class ServerRequests {
  public:
    ServerRequests(const ServerRequests&) = delete;
    ServerRequests& operator=(const ServerRequests&) = delete;

    // The lock client's request is confirmed: the session goes behind the lock.
    virtual void activateSessionLock(SessionLock* lock) = 0;
    // The client asked to unlock, and SessionState allows it.
    virtual void unlockSession() = 0;
    // Destroys `lock`.
    virtual void removeSessionLock(SessionLock* lock) = 0;
    virtual void readyForSleepIfLocked() = 0;
    // The shell says the lock is on screen: a waiting sleep goes ahead.
    virtual void sleepReady() = 0;
    // The virtual terminal shows this session.
    [[nodiscard]] virtual bool sessionActive() const = 0;
    virtual void scheduleSessionSave() = 0;

    // Applies what a read of the settings files changed.
    virtual void handleConfigReload(const ConfigReloadResult& result) = 0;
    // Tells the shell what is wrong in the settings files.
    virtual void showConfigDiagnostics() = 0;

    // The layout in use, or the list of layouts, changed: the IPC clients hear of it.
    virtual void keyboardLayoutChanged() = 0;
    // An input device came or went.
    virtual void updateSeatCapabilities() = 0;
    [[nodiscard]] virtual std::vector<InputDeviceInfo> inputDevices() const = 0;
    virtual void addPointer(wlr_input_device* device) = 0;
    // Made at the first call; it leaves with the settings that need it.
    [[nodiscard]] virtual AssistPointer& assistPointer() = 0;
    // Whether the user moves `device` by hand; false for the ones a program drives.
    [[nodiscard]] virtual bool physicalInputDevice(const wlr_input_device* device) const = 0;
    // Whether touch works now: switched on, or the only way left to switch it on.
    [[nodiscard]] virtual bool touchOn() const = 0;
    // Each touch or tablet event starts with the output its device covers now.
    virtual void remapTouches() = 0;
    virtual void remapTablets() = 0;
    [[nodiscard]] virtual wlr_tablet_v2_tablet* tabletV2FromWlr(const wlr_tablet* tablet) const = 0;

    // Continuations such as releases and repeats still reset the idle timer, but only a new press or motion may wake
    // outputs that were powered off through a DPMS action.
    virtual void notifyIdleActivity() = 0;
    // A deliberate press, touch or scroll also withdraws a pending utility shortcut offer.
    virtual void notifyInputActivity() = 0;
    // Pointer, touch and tablet movement wakes outputs but keeps an offer: its reply re-validates the placement.
    virtual void notifyMotionActivity() = 0;
    // A scroll, touch, pen tip or touchpad gesture: a held modifier key was used, not tapped.
    virtual void otherInputUsed() = 0;
    // A lock client was granted the lock and the desktop still shows: key presses belong to nobody.
    [[nodiscard]] virtual bool lockPending() const = 0;
    // The login screen's last picture covers the desktop: input can be the rest of a password and belongs to nobody.
    [[nodiscard]] virtual bool desktopCovered() const = 0;

    // The user's answer to the confirmation panel, for what it asked.
    virtual void requestSessionExit() = 0;
    virtual void confirmScreenCastDynamic() = 0;
    virtual void confirmInputEmulation() = 0;
    virtual void confirmInputCapture(bool remember) = 0;
    virtual void confirmLayerShellAccess(bool remember) = 0;
    virtual void dismissConfirmation() = 0;

    virtual void setOutputMirror(Output& target, Output* source) = 0;
    // Whether the closed lid keeps `output` on, and what Settings shows as its rotation.
    [[nodiscard]] virtual bool lidHoldShown(const Output& output) = 0;
    [[nodiscard]] virtual std::string_view rotationStatus(const Output& output) const = 0;
    // A client captures `source` now.
    [[nodiscard]] virtual bool sourceCaptured(const wlr_ext_image_capture_source_v1* source) const = 0;

    // Whether `client` is the desktop's own shell.
    [[nodiscard]] virtual bool isSessionShell(const wl_client* client) = 0;
    // The shell started an app with this token: its first window may take the focus.
    virtual void trustActivationToken(std::string_view tokenName) = 0;
    // The workspace where a utility window opens by its shortcut now, or null; and opening it there.
    [[nodiscard]] virtual Workspace* utilityShortcutTarget(View& view) const = 0;
    virtual void presentUtility(View& view, Workspace& target) = 0;

    // The confirmation panel went away, with or without an answer.
    virtual void confirmationHidden(bool globalShortcuts) = 0;
    // Takes over a new window and places it by the launch that opened it.
    virtual View& adoptView(std::unique_ptr<View> view) = 0;
    // Shows the Snap Layouts flyout for `view`: at its top centre, or at `at` in layout coordinates.
    virtual void openSnapLayouts(View& view, bool keyboard, std::optional<std::pair<int, int>> at) = 0;
    // The rectangle that shows where a dragged window will land.
    [[nodiscard]] virtual HintRect& insertHint() = 0;
    virtual void hideInsertHint() = 0;
    // The one app icon cache.
    virtual ov::AppIcons& appIcons() = 0;
    virtual void notifyOverviewChanged() = 0;
    virtual void reconcileDynamicWorkspaces() = 0;
    // Runs `action` as `andromeda msg <action>` does, and returns its reply.
    virtual nlohmann::json runAction(std::string_view action) = 0;
    [[nodiscard]] virtual bool hasActionHandler(KeybindAction action) const = 0;
    // Runs the action of `bind`, which has a handler. False, and why in `error`, when it did nothing.
    virtual bool runActionHandler(const Keybind& bind, std::string* error) = 0;
    virtual void submapChanged() = 0;
    // Forks a program the session runs for itself into its own scope under app.slice, where app launches get theirs;
    // it runs without one when the scope cannot be made. As forkChild: the pid, or -1 and errno. `scope` gets the
    // name of the scope that was asked for, empty when none was.
    [[nodiscard]] virtual pid_t forkInOwnScope(
        std::string_view name, const char* description, const std::function<void()>& child, std::string* scope = nullptr
    ) = 0;

    // The session is ending: a log-out, restart or power-off was asked for.
    [[nodiscard]] virtual bool exitingSession() const = 0;

  protected:
    ServerRequests() = default;
    ~ServerRequests() = default;
  };

} // namespace andromeda
