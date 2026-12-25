#include "view/frame_limit.h"

#include <algorithm>
#include <ctime>
#include <sys/timerfd.h>
#include <unistd.h>
#include <vector>
// clang-format off
#include "wlr.h"
extern "C" {
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
}
// clang-format on

namespace andromeda {

  namespace {

    std::vector<FrameLimit*>& limits() {
      static std::vector<FrameLimit*> all;
      return all;
    }

    uint64_t monotonicNs() {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      return static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(now.tv_nsec);
    }

  } // namespace

  FrameLimit::FrameLimit(wl_event_loop* loop, wlr_surface* surface, double framesPerSecond)
      : m_surface(surface), m_framesPerSecond(framesPerSecond), m_pace(framesPerSecond) {
    wl_list_init(&m_callbacks);
    // The event loop's own timers count whole milliseconds, which is 6 frames a second at 120.
    m_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (m_fd >= 0) {
      m_source = wl_event_loop_add_fd(loop, m_fd, WL_EVENT_READABLE, onTimer, this);
    }
    limits().push_back(this);
  }

  FrameLimit::~FrameLimit() {
    std::erase(limits(), this);
    if (m_source != nullptr) {
      wl_event_source_remove(m_source);
    }
    if (m_fd >= 0) {
      close(m_fd);
    }
    const bool waited = !m_held.empty();
    for (const Held& held : m_held) {
      release(held);
    }
    if (waited && m_surface != nullptr) {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      wlr_surface_send_frame_done(m_surface, &now);
    }
  }

  void FrameLimit::release(const Held& held) {
    if (held.buffer != nullptr) {
      wlr_buffer_unlock(held.buffer);
    }
    if (held.source != nullptr) {
      wlr_buffer_unlock(held.source);
    }
  }

  void FrameLimit::frame(uint64_t nowNs, const FramePace::Display& display) {
    const uint64_t untilNs = m_pace.frame(nowNs, display);
    if (untilNs <= nowNs || m_source == nullptr || m_surface == nullptr) {
      return;
    }
    Held held{.untilNs = untilNs};
    if (m_surface->buffer != nullptr) {
      held.buffer = wlr_buffer_lock(&m_surface->buffer->base);
      if (wlr_linux_drm_syncobj_surface_v1_state* sync = wlr_linux_drm_syncobj_v1_get_surface_state(m_surface)) {
        wlr_linux_drm_syncobj_v1_state_signal_release_with_buffer(sync, held.buffer);
      }
    }
    if (m_surface->current.buffer != nullptr) {
      held.source = wlr_buffer_lock(m_surface->current.buffer);
    }
    m_held.push_back(held);
    if (m_held.size() == 1) {
      arm();
    }
  }

  void FrameLimit::arm() {
    itimerspec spec{};
    if (!m_held.empty()) {
      spec.it_value.tv_sec = static_cast<time_t>(m_held.front().untilNs / 1'000'000'000);
      spec.it_value.tv_nsec = static_cast<long>(m_held.front().untilNs % 1'000'000'000);
    }
    timerfd_settime(m_fd, TFD_TIMER_ABSTIME, &spec, nullptr);
  }

  int FrameLimit::onTimer(int fd, uint32_t /*mask*/, void* data) {
    auto* self = static_cast<FrameLimit*>(data);
    uint64_t expirations = 0;
    if (read(fd, &expirations, sizeof(expirations)) != sizeof(expirations)) {
      return 0;
    }
    const uint64_t nowNs = monotonicNs();
    while (!self->m_held.empty() && self->m_held.front().untilNs <= nowNs) {
      const Held held = self->m_held.front();
      self->m_held.pop_front();
      release(held);
    }
    if (self->m_held.empty() && self->m_surface != nullptr) {
      const timespec now{.tv_sec = static_cast<time_t>(nowNs / 1'000'000'000), .tv_nsec = static_cast<long>(nowNs % 1'000'000'000)};
      wlr_surface_send_frame_done(self->m_surface, &now);
    }
    self->arm();
    return 0;
  }

  FrameLimit::SkipHeld::SkipHeld() {
    for (FrameLimit* limit : limits()) {
      if (!limit->m_held.empty() && limit->m_surface != nullptr) {
        wl_list_insert_list(&limit->m_callbacks, &limit->m_surface->current.frame_callback_list);
        wl_list_init(&limit->m_surface->current.frame_callback_list);
      }
    }
  }

  FrameLimit::SkipHeld::~SkipHeld() {
    for (FrameLimit* limit : limits()) {
      if (!wl_list_empty(&limit->m_callbacks) && limit->m_surface != nullptr) {
        wl_list_insert_list(&limit->m_surface->current.frame_callback_list, &limit->m_callbacks);
        wl_list_init(&limit->m_callbacks);
      }
    }
  }

} // namespace andromeda
