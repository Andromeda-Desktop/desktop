#include "wayland/pipe_io.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"

#include <cerrno>
#include <fcntl.h>
#include <limits.h>
#include <memory>
#include <poll.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace pipe_io {
namespace {
ReadResult readPipeUntil(int fd, std::size_t maxBytes, std::chrono::steady_clock::time_point until) {
  ReadResult result;
  char buf[4096];
  while (true) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        until - std::chrono::steady_clock::now());
    pollfd pfd{.fd = fd, .events = POLLIN, .revents = 0};
    const int ready =
        left.count() > 0 ? ::poll(&pfd, 1, static_cast<int>(left.count())) : 0;
    if (ready < 0 && errno == EINTR) {
      continue;
    }
    if (ready <= 0) {
      result.error = ready == 0 ? ReadError::TimedOut : ReadError::Failed;
      break;
    }
    const ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n < 0) {
      result.error = ReadError::Failed;
      break;
    }
    if (n == 0) {
      break;
    }
    result.bytes.append(buf, static_cast<std::size_t>(n));
    if (result.bytes.size() > maxBytes) {
      result.error = ReadError::TooLarge;
      break;
    }
  }
  if (!result.ok()) {
    result.bytes.clear();
  }
  ::close(fd);
  return result;
}
} // namespace

ReadResult readPipe(int fd, std::size_t maxBytes, std::chrono::milliseconds deadline) {
  return readPipeUntil(fd, maxBytes, std::chrono::steady_clock::now() + deadline);
}

void readPipeAsync(int fd, std::size_t maxBytes, std::weak_ptr<void> alive,
                   std::function<void(ReadResult)> done) {
  const auto deadline = std::chrono::steady_clock::now() + kReadDeadline;
  BlockingPool::instance().run([fd, maxBytes, deadline, alive = std::move(alive),
                               done = std::move(done)]() mutable {
    DeferredCall::callLater(
        [alive, done, result = readPipeUntil(fd, maxBytes, deadline)]() mutable {
          if (!alive.expired()) {
            done(std::move(result));
          }
        });
  });
}

void sendBytes(int fd, std::string bytes) {
  if (bytes.size() <= PIPE_BUF) {
    writeAll(fd, bytes);
    ::close(fd);
    return;
  }
  struct Writer {
    int fd;
    ~Writer() { ::close(fd); }
  };
  auto pipe = std::make_shared<Writer>(fd);
  BlockingPool::instance().run([pipe, bytes = std::move(bytes)] {
    const int flags = ::fcntl(pipe->fd, F_GETFL);
    if (flags < 0 || ::fcntl(pipe->fd, F_SETFL, flags | O_NONBLOCK) < 0) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::size_t offset = 0;
    while (offset < bytes.size()) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
          deadline - std::chrono::steady_clock::now()).count();
      if (left <= 0) return;
      pollfd target{.fd = pipe->fd, .events = POLLOUT, .revents = 0};
      const int ready = ::poll(&target, 1, static_cast<int>(left));
      if (ready < 0 && errno == EINTR) continue;
      if (ready <= 0 || !(target.revents & POLLOUT)) return;
      const auto n = ::write(pipe->fd, bytes.data() + offset, bytes.size() - offset);
      if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
      if (n <= 0) return;
      offset += static_cast<std::size_t>(n);
    }
  });
}

void writeAll(int fd, const std::string &bytes) {
  std::size_t done = 0;
  while (done < bytes.size()) {
    const ssize_t n = ::write(fd, bytes.data() + done, bytes.size() - done);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      break;
    }
    done += static_cast<std::size_t>(n);
  }
}
} // namespace pipe_io
