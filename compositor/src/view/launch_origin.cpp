#include "view/launch_origin.h"

#include <utility>
#include <wayland-server-core.h>

namespace andromeda {

  LaunchOrigin::~LaunchOrigin() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  bool LaunchOrigin::begin(Start start, wl_event_loop* loop, int (*onTimeout)(void*), void* data) {
    if (start.token.empty() || start.anchor == nullptr || start.anchor->workspace == nullptr || pending() || m_token) {
      return false;
    }
    wl_event_source* timer = nullptr;
    if (start.timeoutMsec > 0) {
      timer = wl_event_loop_add_timer(loop, onTimeout, data);
      if (timer == nullptr || wl_event_source_timer_update(timer, static_cast<int>(start.timeoutMsec)) < 0) {
        if (timer != nullptr) {
          wl_event_source_remove(timer);
        }
        return false;
      }
    }
    m_anchor = std::move(start.anchor);
    m_workspaceId = std::move(start.workspaceId);
    m_scratchpad = start.scratchpad;
    m_token = start.token;
    m_timer = timer;
    return true;
  }

  Workspace* LaunchOrigin::clear() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
      m_timer = nullptr;
    }
    Workspace* const reserved = workspace();
    m_anchor.reset();
    m_workspaceId.clear();
    m_scratchpad.clear();
    return reserved;
  }

} // namespace andromeda
