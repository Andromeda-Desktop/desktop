#include "lock/presentation_deadline.h"

#include <cassert>
#include <cerrno>
#include <chrono>
#include <fcntl.h>

namespace {
  using andromeda::PresentationDeadline;
  using Clock = std::chrono::steady_clock;
  using namespace std::chrono_literals;

  bool failPrimary = false;
  bool failFdRegistration = false;
  int backupRegistrations = 0;
  int backupFd = -1;

  int fired(void* data) {
    ++*static_cast<int*>(data);
    return 0;
  }

  void dispatchUntilFired(wl_event_loop* loop, const int& count) {
    const auto limit = Clock::now() + 2s;
    while (count == 0 && Clock::now() < limit) {
      assert(wl_event_loop_dispatch(loop, 50) == 0);
    }
    assert(count == 1);
  }
} // namespace

extern "C" int __real_wl_event_source_timer_update(wl_event_source*, int);
extern "C" int __wrap_wl_event_source_timer_update(wl_event_source* source, int delay) {
  if (failPrimary) {
    errno = ENOMEM;
    return -1;
  }
  return __real_wl_event_source_timer_update(source, delay);
}

extern "C" wl_event_source* __real_wl_event_loop_add_fd(wl_event_loop*, int, uint32_t, wl_event_loop_fd_func_t, void*);
extern "C" wl_event_source* __wrap_wl_event_loop_add_fd(wl_event_loop* loop, int fd, uint32_t mask,
                                                       wl_event_loop_fd_func_t callback, void* data) {
  ++backupRegistrations;
  backupFd = fd;
  if (failFdRegistration) {
    errno = ENOMEM;
    return nullptr;
  }
  return __real_wl_event_loop_add_fd(loop, fd, mask, callback, data);
}

int main() {
  auto* loop = wl_event_loop_create();
  assert(loop != nullptr);
  {
    PresentationDeadline deadline;
    int calls = 0;
    auto* primary = wl_event_loop_add_timer(loop, fired, &calls);
    assert(primary != nullptr);
    assert(deadline.arm(loop, primary, 50, fired, &calls) == PresentationDeadline::ArmResult::Primary);
    dispatchUntilFired(loop, calls);
    assert(backupRegistrations == 0);
    wl_event_source_remove(std::exchange(primary, nullptr));

    failPrimary = true;
    calls = 0;
    primary = wl_event_loop_add_timer(loop, fired, &calls);
    assert(primary != nullptr);
    const auto started = Clock::now();
    assert(deadline.arm(loop, primary, 50, fired, &calls) == PresentationDeadline::ArmResult::Backup);
    assert(primary == nullptr && calls == 0 && backupRegistrations == 1);
    dispatchUntilFired(loop, calls);
    assert(Clock::now() - started >= 50ms);
    assert(fcntl(backupFd, F_GETFD) == -1 && errno == EBADF);
    assert(wl_event_loop_dispatch(loop, 10) == 0 && calls == 1);

    // A missing primary source can also use the backup. Cancel on early successful presentation.
    calls = 0;
    assert(deadline.arm(loop, primary, 20, fired, &calls) == PresentationDeadline::ArmResult::Backup);
    deadline.cancelBackup();
    assert(fcntl(backupFd, F_GETFD) == -1 && errno == EBADF);
    assert(wl_event_loop_dispatch(loop, 40) == 0 && calls == 0);

    // Even when both event sources fail, setup does not pretend that the deadline elapsed.
    failFdRegistration = true;
    assert(deadline.arm(loop, primary, 20, fired, &calls) == PresentationDeadline::ArmResult::Unavailable);
    assert(fcntl(backupFd, F_GETFD) == -1 && errno == EBADF);
    assert(wl_event_loop_dispatch(loop, 40) == 0 && calls == 0);

    failFdRegistration = false;
    assert(deadline.arm(loop, primary, 20, fired, &calls) == PresentationDeadline::ArmResult::Backup);
  }
  assert(fcntl(backupFd, F_GETFD) == -1 && errno == EBADF);
  assert(wl_event_loop_dispatch(loop, 40) == 0);
  wl_event_loop_destroy(loop);
}
