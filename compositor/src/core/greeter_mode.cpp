#include "core/greeter_mode.h"

#include "core/log.h"
#include "core/process.h"

#include <cerrno>
#include <cstring>
#include <unistd.h>
#include <utility>
#include <wayland-server-core.h>

namespace andromeda {

  namespace {
    constexpr Logger kLog("greeter");
    bool g_greeterMode = false;
  } // namespace

  bool greeterMode() { return g_greeterMode; }
  void setGreeterMode(bool enabled) { g_greeterMode = enabled; }

  GreeterChild::GreeterChild(wl_event_loop* loop, const char* command, std::function<void(bool endedWell)> onExit)
      : m_completionFd(startShellCommand(command)), m_onExit(std::move(onExit)) {
    if (m_completionFd < 0) {
      kLog.error("greeter: cannot start it: {}", std::strerror(errno));
      return;
    }
    m_source = wl_event_loop_add_fd(loop, m_completionFd, WL_EVENT_READABLE, handleExit, this);
    kLog.info("greeter: started command='{}'", command);
  }

  GreeterChild::~GreeterChild() {
    if (m_source != nullptr) {
      wl_event_source_remove(m_source);
    }
    if (m_completionFd >= 0) {
      close(m_completionFd);
    }
  }

  int GreeterChild::handleExit(int /*fd*/, uint32_t /*mask*/, void* data) {
    auto* self = static_cast<GreeterChild*>(data);
    wl_event_source_remove(self->m_source);
    self->m_source = nullptr;
    const bool endedWell = shellCommandSucceeded(std::exchange(self->m_completionFd, -1));
    kLog.info("greeter: it {}", endedWell ? "ended" : "failed or was killed");
    self->m_onExit(endedWell);
    return 0;
  }

} // namespace andromeda
