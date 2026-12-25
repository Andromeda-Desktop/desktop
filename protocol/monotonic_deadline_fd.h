#pragma once

#include <cstdint>
#include <sys/timerfd.h>
#include <unistd.h>

namespace andromeda {
  // Only a one-shot wakeup descriptor. The caller registers it with its existing event loop.
  inline int openMonotonicDeadlineFd(int delayMs) {
    const int fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (fd < 0) return -1;
    itimerspec spec{};
    spec.it_value.tv_sec = delayMs / 1000;
    spec.it_value.tv_nsec = (delayMs % 1000) * 1000000L;
    if (timerfd_settime(fd, 0, &spec, nullptr) == 0) return fd;
    close(fd);
    return -1;
  }

  // Sets one of these to a CLOCK_MONOTONIC time in nanoseconds; 0 stops it. Either way what it had to say is gone.
  inline bool setMonotonicDeadline(int fd, std::uint64_t atNs) {
    itimerspec spec{};
    spec.it_value.tv_sec = static_cast<time_t>(atNs / 1'000'000'000);
    spec.it_value.tv_nsec = static_cast<long>(atNs % 1'000'000'000);
    return timerfd_settime(fd, TFD_TIMER_ABSTIME, &spec, nullptr) == 0;
  }
}
