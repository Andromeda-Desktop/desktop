#pragma once

#include <thread>

namespace sdbus {
  class IConnection;
}

// Runs a connection's event loop on its own thread; use it instead of sdbus's enterEventLoopAsync. sdbus throws from
// its loop when the bus goes away (the session ends), and on sdbus's bare thread that throw ends the process. Here
// the loop ends and the connection's calls fail as sdbus::Error on the caller's thread.
// Declare it right after the connection it runs: it stops before the connection goes, after its proxies.
class BusThread {
public:
  explicit BusThread(sdbus::IConnection& connection);
  ~BusThread();
  BusThread(const BusThread&) = delete;
  BusThread& operator=(const BusThread&) = delete;

private:
  sdbus::IConnection& m_connection;
  std::thread m_thread;
};
