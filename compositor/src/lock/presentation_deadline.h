#pragma once

#include <cerrno>
#include <cstdint>
#include <sys/timerfd.h>
#include <unistd.h>
#include <utility>
#include <wayland-server-core.h>

namespace andromeda {

  // Only allocates a backup on failure of the Wayland presentation timer. Both paths invoke
  // the same existing timeout; setup failure must not be treated as if that timeout elapsed.
  class PresentationDeadline {
  public:
    enum class ArmResult { Primary, Backup, Unavailable };

    PresentationDeadline() = default;
    ~PresentationDeadline() { cancelBackup(); }
    PresentationDeadline(const PresentationDeadline&) = delete;
    PresentationDeadline& operator=(const PresentationDeadline&) = delete;

    [[nodiscard]] ArmResult arm(wl_event_loop* loop, wl_event_source*& primary, int delayMs,
                                wl_event_loop_timer_func_t callback, void* context) {
      cancelBackup();
      if (primary != nullptr && wl_event_source_timer_update(primary, delayMs) == 0) {
        return ArmResult::Primary;
      }
      // A failed re-arm is not a trustworthy timer for the new phase. Retire it before installing the backup.
      if (primary != nullptr) {
        wl_event_source_remove(std::exchange(primary, nullptr));
      }
      m_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
      if (m_fd < 0) {
        return ArmResult::Unavailable;
      }
      itimerspec spec{};
      spec.it_value.tv_sec = delayMs / 1000;
      spec.it_value.tv_nsec = (delayMs % 1000) * 1000000L;
      if (timerfd_settime(m_fd, 0, &spec, nullptr) == 0) {
        m_source = wl_event_loop_add_fd(loop, m_fd, WL_EVENT_READABLE, onReadable, this);
      }
      if (m_source == nullptr) {
        cancelBackup();
        return ArmResult::Unavailable;
      }
      m_callback = callback;
      m_context = context;
      return ArmResult::Backup;
    }

    void cancelBackup() {
      if (m_source != nullptr) {
        wl_event_source_remove(std::exchange(m_source, nullptr));
      }
      if (m_fd >= 0) {
        close(std::exchange(m_fd, -1));
      }
      m_callback = nullptr;
      m_context = nullptr;
    }

  private:
    static int onReadable(int fd, uint32_t mask, void* data) {
      auto* self = static_cast<PresentationDeadline*>(data);
      if ((mask & WL_EVENT_READABLE) == 0) {
        self->cancelBackup();
        return 0;
      }
      std::uint64_t expirations = 0;
      ssize_t size;
      do {
        size = read(fd, &expirations, sizeof(expirations));
      } while (size < 0 && errno == EINTR);
      if (size < 0 && errno == EAGAIN) {
        return 0;
      }
      const auto callback = self->m_callback;
      void* const context = self->m_context;
      self->cancelBackup();
      return size == sizeof(expirations) && expirations != 0 ? callback(context) : 0;
    }

    wl_event_source* m_source = nullptr;
    wl_event_loop_timer_func_t m_callback = nullptr;
    void* m_context = nullptr;
    int m_fd = -1;
  };

} // namespace andromeda
