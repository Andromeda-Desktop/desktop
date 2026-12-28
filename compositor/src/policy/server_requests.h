#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <sys/types.h>

struct wlr_input_device;

namespace andromeda {

  class AssistPointer;
  class SessionLock;
  class View;
  struct Keybind;

  // What input, overview, lock and Xwayland ask that only Server can do, because it orders many other parts. Server
  // implements it; the calls are direct.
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

    // The layout in use, or the list of layouts, changed: the IPC clients hear of it.
    virtual void keyboardLayoutChanged() = 0;
    // An input device came or went.
    virtual void updateSeatCapabilities() = 0;
    virtual void addPointer(wlr_input_device* device) = 0;
    // Made at the first call; it leaves with the settings that need it.
    [[nodiscard]] virtual AssistPointer& assistPointer() = 0;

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

    // The user's answer to the confirmation panel, for what it asked.
    virtual void requestSessionExit() = 0;
    virtual void confirmScreenCastDynamic() = 0;
    virtual void confirmInputEmulation() = 0;
    virtual void confirmInputCapture(bool remember) = 0;
    virtual void confirmLayerShellAccess(bool remember) = 0;
    virtual void dismissConfirmation() = 0;

    // The confirmation panel went away, with or without an answer.
    virtual void confirmationHidden(bool globalShortcuts) = 0;
    // Takes over a new window and places it by the launch that opened it.
    virtual View& adoptView(std::unique_ptr<View> view) = 0;
    // Runs `action` as `andromeda msg <action>` does, and returns its reply.
    virtual nlohmann::json runAction(std::string_view action) = 0;
    // Runs the action of `bind`, which has a handler (actions.h). False, and why in `error`, when it did nothing.
    virtual bool runActionHandler(const Keybind& bind, std::string* error) = 0;
    virtual void submapChanged() = 0;
    // Forks a program the session runs for itself into its own scope under app.slice, where app launches get theirs;
    // it runs without one when the scope cannot be made. As forkChild: the pid, or -1 and errno.
    [[nodiscard]] virtual pid_t
    forkInOwnScope(std::string_view name, const char* description, const std::function<void()>& child) = 0;

    // The session is ending: a log-out, restart or power-off was asked for.
    [[nodiscard]] virtual bool exitingSession() const = 0;

  protected:
    ServerRequests() = default;
    ~ServerRequests() = default;
  };

} // namespace andromeda
