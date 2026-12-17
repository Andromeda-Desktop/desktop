#pragma once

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
}
