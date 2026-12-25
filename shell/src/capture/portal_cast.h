#pragma once

#include "capture/screencopy_capture.h"
#include "dbus/name_owner_watch.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>

class SessionBus;

// One ScreenCast portal session: the pictures of a screen as a PipeWire stream. Our portal's picker asks which screen
// the first time in a shell session; later casts reuse the choice through the restore token.
class PortalCast {
public:
  struct Stream {
    int fd = -1; // PipeWire remote; valid while the callback runs
    std::uint32_t node = 0;
    LogicalRect screen;
  };
  // An error is empty when the user cancelled the picker. Runs once, never inside open().
  using Done = std::function<void(std::expected<Stream, std::string>)>;

  // The token outlives the cast; it is updated with every cast.
  PortalCast(SessionBus& bus, std::string& restoreToken);
  // Ends the cast.
  ~PortalCast();
  PortalCast(const PortalCast&) = delete;
  PortalCast& operator=(const PortalCast&) = delete;

  void open(bool pointer, Done done);

private:
  using Results = std::map<std::string, sdbus::Variant>;

  void request(
      const std::string& method, std::function<void(const Results&)> onResponse,
      std::function<void(sdbus::IProxy&, Results)> call
  );
  void selectSources();
  void start();
  void openRemote(std::uint32_t node, LogicalRect screen);
  void fail(std::string reason);
  // The reply handler of a call that only reports its error.
  [[nodiscard]] std::function<void(std::optional<sdbus::Error>, sdbus::ObjectPath)> failOnError();

  SessionBus& m_bus;
  std::string& m_restoreToken;
  bool m_pointer = true;
  Done m_done;
  std::unique_ptr<sdbus::IProxy> m_portal;
  std::unique_ptr<sdbus::IProxy> m_request;
  NameOwnerWatch m_ownerWatch;
  std::string m_session;
  // Handlers run inside the proxies above, so what may destroy this cast runs later, if it is still there.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
