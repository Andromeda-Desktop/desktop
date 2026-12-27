#include "app/frozen_end.h"

#include "compositors/andromeda/andromeda_runtime.h"
#include "protocols/ipc_channel.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace frozen_end {

  namespace {

    // Both are far more than an answer from a compositor that runs.
    constexpr auto kAnswerTimeout = std::chrono::milliseconds(500);
    constexpr std::size_t kAnswerBytes = 65536;

    // The shell waits for the compositor in many places (a surface's first size, a buffer). A held compositor restarts
    // by its own watch, or stays because the kernel holds it: a new shell would only wait again.
    bool compositorSilent(const std::string& socket) {
      if (socket.empty()) {
        return false;
      }
      const auto reply = ipc::request(
          socket, "{\"cmd\":\"keyboard-layouts\"}\n", ipc::EndOfRequest::KeepOpen, kAnswerBytes,
          std::chrono::steady_clock::now() + kAnswerTimeout
      );
      return reply.status == ipc::Status::TimedOut;
    }

    // Mesa can run a driver call on a thread of its own while the main loop waits for that thread. A process with a
    // thread the kernel holds could not end anyway.
    bool threadInKernel() {
      std::error_code ec;
      for (auto it = std::filesystem::directory_iterator("/proc/self/task", ec); !ec && it != std::default_sentinel;
           it.increment(ec)) {
        const andromeda::LoopSample thread = andromeda::lookAtLoop(it->path().string() + "/");
        if (thread.state == 'D' || thread.syscall == SYS_ioctl) {
          return true;
        }
      }
      return false;
    }

  } // namespace

  bool HungTime::look(std::uint64_t startNs, const andromeda::LoopSample& now, bool heldUp) {
    const andromeda::LoopSample before = std::exchange(m_before, now);
    if (startNs != m_startNs) {
      m_startNs = startNs;
      m_hungNs = 0;
      return false;
    }
    const std::uint64_t took = now.atNs - before.atNs;
    if (heldUp || took > kFarApartNs || andromeda::judgeLoop(before, now) == andromeda::LoopVerdict::Waiting) {
      return false;
    }
    m_hungNs += took;
    return m_hungNs >= m_limitNs;
  }

  void install(andromeda::stall::Watch& watch, std::uint64_t hungNs) {
    if (!andromeda::isDirectSystemdService(::getpid(), std::getenv("SYSTEMD_EXEC_PID"))) {
      return;
    }
    watch.endFrozen(
        kExitCode,
        [hung = HungTime(hungNs), task = std::format("/proc/self/task/{}/", ::gettid()),
         socket = compositors::andromeda::AndromedaRuntime::environmentSocketPath()](std::uint64_t startNs) mutable {
          const andromeda::LoopSample now = andromeda::lookAtLoop(task);
          return hung.look(startNs, now, threadInKernel() || compositorSilent(socket));
        }
    );
  }

} // namespace frozen_end
