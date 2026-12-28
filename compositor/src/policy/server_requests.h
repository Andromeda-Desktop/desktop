#pragma once

#include <cstdint>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

namespace andromeda {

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

    // The confirmation panel went away, with or without an answer.
    virtual void confirmationHidden(bool globalShortcuts) = 0;
    // Takes over a new window and places it by the launch that opened it.
    virtual View& adoptView(std::unique_ptr<View> view) = 0;
    // Runs `action` as `andromeda msg <action>` does, and returns its reply.
    virtual nlohmann::json runAction(std::string_view action) = 0;
    // Runs the action of `bind`, which has a handler (actions.h). False, and why in `error`, when it did nothing.
    virtual bool runActionHandler(const Keybind& bind, std::string* error) = 0;
    virtual void submapChanged() = 0;

    // The session is ending: a log-out, restart or power-off was asked for.
    [[nodiscard]] virtual bool exitingSession() const = 0;

  protected:
    ServerRequests() = default;
    ~ServerRequests() = default;
  };

} // namespace andromeda
