#pragma once

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <fcntl.h>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace andromeda {

  // What `produce()` returns, made in a child process that may throw, crash or hang without this one noticing more than
  // nullopt. For files that may be the reason why this process crashed before. Call it while the process has one
  // thread.
  template <typename Produce> std::optional<std::string> guardedRead(std::chrono::milliseconds limit, Produce produce) {
    int pipe[2];
    if (::pipe2(pipe, O_CLOEXEC) != 0) {
      return std::nullopt;
    }
    const pid_t child = ::fork();
    if (child == 0) {
      ::prctl(PR_SET_PDEATHSIG, SIGKILL);
      std::string text;
      try {
        text = produce();
      } catch (...) {
        ::_exit(1);
      }
      for (std::string_view left = text; !left.empty();) {
        const ssize_t n = ::write(pipe[1], left.data(), left.size());
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n <= 0) {
          ::_exit(1);
        }
        left.remove_prefix(static_cast<std::size_t>(n));
      }
      ::_exit(0);
    }
    ::close(pipe[1]);
    if (child < 0) {
      ::close(pipe[0]);
      return std::nullopt;
    }
    std::string text;
    const auto end = std::chrono::steady_clock::now() + limit;
    bool whole = false;
    while (!whole) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
      pollfd ready{.fd = pipe[0], .events = POLLIN, .revents = 0};
      const int polled = left.count() > 0 ? ::poll(&ready, 1, static_cast<int>(left.count())) : 0;
      if (polled < 0 && errno == EINTR) {
        continue;
      }
      if (polled <= 0) {
        break;
      }
      std::array<char, 4096> buffer{};
      const ssize_t n = ::read(pipe[0], buffer.data(), buffer.size());
      if (n > 0) {
        text.append(buffer.data(), static_cast<std::size_t>(n));
      } else if (n == 0) {
        whole = true;
      } else if (errno != EINTR) {
        break;
      }
    }
    ::close(pipe[0]);
    if (!whole) {
      ::kill(child, SIGKILL);
    }
    int status = 0;
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    if (!whole || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      return std::nullopt;
    }
    return text;
  }

} // namespace andromeda
