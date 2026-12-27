#pragma once

#include "capture/recording_state.h"
#include "compositors/screencopy_capture.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>

class SessionBus;

// One ScreenCast session of our own portal: a screen or one window as a PipeWire stream. The shell names the source, so
// no picker asks; the portal lets nobody else but the frontend in.
class PortalCast {
public:
  struct Stream {
    std::uint32_t node = 0; // on the session's own PipeWire
    LogicalRect screen;     // a screen's place in the layout; a window has only a size
  };
  // Runs once, never inside open().
  using Done = std::function<void(std::expected<Stream, std::string>)>;

  explicit PortalCast(SessionBus& bus);
  // Ends the cast.
  ~PortalCast();
  PortalCast(const PortalCast&) = delete;
  PortalCast& operator=(const PortalCast&) = delete;

  void open(const capture_session::ScreenTarget& screen, bool pointer, Done done);
  void open(const capture_session::WindowTarget& window, bool pointer, Done done);

private:
  using Results = std::map<std::string, sdbus::Variant>;

  void open(std::uint32_t type, Results source, bool pointer, Done done);
  // Calls `method` with a request handle and the session; `next` gets the results of a call that went well.
  template <typename... Args> void call(const char* method, std::function<void(const Results&)> next, Args&&... args);
  void finish(std::expected<Stream, std::string> result);

  SessionBus& m_bus;
  Done m_done;
  std::unique_ptr<sdbus::IProxy> m_portal;
  std::string m_session;
  // Handlers run inside the proxy above, so what may destroy this cast runs later, if it is still there.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
