#include "dbus/bus_thread.h"

#include "core/log.h"
#include "core/sys/sys.h"

#include <sdbus-c++/sdbus-c++.h>

namespace {
  constexpr Logger kLog("bus_thread");
}

BusThread::BusThread(sdbus::IConnection& connection) : m_connection(connection) {
  m_thread = std::thread([&connection] {
    // A thread starts with the name of the thread that made it, such as a worker that exits when idle.
    sys::setCurrentThreadName("dsk-bus");
    try {
      connection.enterEventLoop();
    } catch (const sdbus::Error& e) {
      kLog.warn("bus loop ended: {}", e.getMessage());
    }
  });
}

BusThread::~BusThread() {
  try {
    m_connection.leaveEventLoop();
  } catch (const sdbus::Error& e) {
    kLog.warn("bus loop did not take the stop: {}", e.getMessage());
  }
  m_thread.join();
}
