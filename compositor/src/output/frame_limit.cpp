#include "output/frame_limit.h"

#include <algorithm>
#include <ctime>
#include <utility>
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

  FrameLimit::FrameLimit(wl_event_loop* loop, wlr_surface* surface, double framesPerSecond, std::function<bool()> shown)
      : m_surface(surface), m_framesPerSecond(framesPerSecond), m_pace(framesPerSecond), m_shown(std::move(shown)), m_loop(loop) {
    wl_list_init(&m_callbacks);
    limits().push_back(this);
  }

  FrameLimit::~FrameLimit() {
    std::erase(limits(), this);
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
    if (untilNs <= nowNs || m_surface == nullptr) {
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
    if (!m_timer.set(m_loop, m_held.empty() ? 0 : m_held.front().untilNs)) {
      // Without a timer nothing would give these back.
      for (const Held& held : m_held) {
        release(held);
      }
      m_held.clear();
    }
  }

  void FrameLimit::onTimer(void* data) {
    auto* self = static_cast<FrameLimit*>(data);
    const uint64_t nowNs = monotonicNs();
    while (!self->m_held.empty() && self->m_held.front().untilNs <= nowNs) {
      const Held held = self->m_held.front();
      self->m_held.pop_front();
      release(held);
    }
    if (self->m_held.empty() && self->m_surface != nullptr && self->m_shown()) {
      const timespec now{.tv_sec = static_cast<time_t>(nowNs / 1'000'000'000), .tv_nsec = static_cast<long>(nowNs % 1'000'000'000)};
      wlr_surface_send_frame_done(self->m_surface, &now);
    }
    self->arm();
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
