#pragma once

#include "protocols/monotonic_deadline_fd.h"

#include <cstdint>
#include <unistd.h>
#include <utility>
#include <wayland-server-core.h>

namespace andromeda {

  // A one-shot timer of the compositor's event loop at a CLOCK_MONOTONIC time in nanoseconds. The loop's own timers
  // count whole milliseconds, which is too coarse next to a refresh of the display.
  class PreciseTimer {
  public:
    using Callback = void (*)(void* data);

    PreciseTimer(Callback callback, void* data) : m_callback(callback), m_data(data) {}
    ~PreciseTimer() { reset(); }
    PreciseTimer(const PreciseTimer&) = delete;
    PreciseTimer& operator=(const PreciseTimer&) = delete;

    // When it goes off, 0 while it is not set.
    [[nodiscard]] uint64_t at() const { return m_at; }

    // 0 stops it. False when the system has no timer to give.
    bool set(wl_event_loop* loop, uint64_t atNs) {
      if (atNs == m_at) {
        return true;
      }
      m_at = 0;
      if (m_source == nullptr) {
        if (atNs == 0) {
          return true;
        }
        m_fd = openMonotonicDeadlineFd(0);
        m_source = m_fd >= 0 ? wl_event_loop_add_fd(loop, m_fd, WL_EVENT_READABLE, onReadable, this) : nullptr;
      }
      if (m_source == nullptr || !setMonotonicDeadline(m_fd, atNs)) {
        return false;
      }
      m_at = atNs;
      return true;
    }

    void reset() {
      m_at = 0;
      if (m_source != nullptr) {
        wl_event_source_remove(std::exchange(m_source, nullptr));
      }
      if (m_fd >= 0) {
        close(std::exchange(m_fd, -1));
      }
    }

  private:
    static int onReadable(int fd, uint32_t /*mask*/, void* data) {
      auto* self = static_cast<PreciseTimer*>(data);
      uint64_t expirations = 0;
      // Set again or stopped between the expiry and this call: there is nothing to read.
      if (read(fd, &expirations, sizeof(expirations)) == sizeof(expirations) && std::exchange(self->m_at, 0) != 0) {
        self->m_callback(self->m_data);
      }
      return 0;
    }

    Callback m_callback;
    void* m_data;
    int m_fd = -1;
    wl_event_source* m_source = nullptr;
    uint64_t m_at = 0;
  };

} // namespace andromeda
