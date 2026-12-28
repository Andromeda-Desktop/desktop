#pragma once

#include "app/document_open_bus.h"

#include <functional>
#include <map>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <vector>

class SessionBus;

// One process per app: the first launch owns the app id on the session bus and serves org.freedesktop.Application
// (what DBusActivatable=true and `gapplication launch` call). A later launch forwards its files or an Activate to
// the owner and exits.
class SingleInstance {
public:
  enum class Role : std::uint8_t {
    Primary,   // this process owns the name and serves the interface
    Forwarded, // another process owns it and took the request; exit now
    Alone,     // no session bus: run without single-instance
    AlreadyRunning, // service bootstrap only: the owner receives the actual request from D-Bus
  };

  struct Handlers {
    // activationToken is the xdg-activation token of the launch, or empty.
    std::function<void(const std::string& activationToken)> activate;
    std::function<void(const std::vector<std::string>& uris, const std::string& activationToken)> open;
    // parameter: the string values of the action's parameter (s or as), else empty.
    std::function<void(const std::string& action, const std::vector<std::string>& parameter, const std::string& activationToken)>
        action;
    std::function<bool()> quitting;
    document_open_bus::Callbacks documentOpen;
  };

  SingleInstance(SessionBus* bus, std::string appId);
  ~SingleInstance();

  SingleInstance(const SingleInstance&) = delete;
  SingleInstance& operator=(const SingleInstance&) = delete;

  // uris empty = Activate; a non-empty `action` forwards ActivateAction(action, uris) instead. The launch's
  // XDG_ACTIVATION_TOKEN goes along as platform data.
  Role claim(const std::vector<std::string>& uris, Handlers handlers, const std::string& action = {},
             bool serviceStart = false);
  // Reject before adopting a request. A sender can distinguish this from an ambiguous transport failure.
  static void requireLiveOwner(bool quitting);
  // Before the app is built: true when the name has an owner and it took the request. Claims nothing.
  bool forwardIfRunning(const std::vector<std::string>& uris, const std::string& action);

  // The unique bus name that sent the last Open; empty before one came.
  [[nodiscard]] const std::string& lastSender() const noexcept { return m_sender; }

  // "/dev/andromeda/Files" for "dev.andromeda.Files", as the freedesktop spec maps an app id to a path.
  [[nodiscard]] static std::string objectPathFor(std::string_view appId);

private:
  bool hasOwner() const;
  bool forward(const std::vector<std::string>& uris, const std::string& action);
  void serve();
  void checkOwner() const;

  SessionBus* m_bus = nullptr;
  std::string m_appId;
  std::string m_sender;
  Handlers m_handlers;
  std::unique_ptr<sdbus::IObject> m_object;
};
