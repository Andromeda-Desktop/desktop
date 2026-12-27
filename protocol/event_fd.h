#pragma once

#include <sys/eventfd.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>

// The Linux wake signal between a thread and a poll loop (AR3), for every binary: libc only. andromeda-ui code uses
// sys::WakeFd and the compositor MainLoopWorker, which are built on it.
namespace event_fd {

  // Nonblocking and close-on-exec; -1 and errno on failure.
  [[nodiscard]] inline int open() { return ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC); }

  // False and errno when the wake could not be queued. A full counter already wakes the loop.
  inline bool signal(int fd) {
    const std::uint64_t one = 1;
    return ::write(fd, &one, sizeof(one)) == static_cast<ssize_t>(sizeof(one)) || errno == EAGAIN;
  }

  // Takes every waiting signal at once.
  inline void drain(int fd) {
    std::uint64_t count = 0;
    [[maybe_unused]] const ssize_t got = ::read(fd, &count, sizeof(count));
  }

} // namespace event_fd
