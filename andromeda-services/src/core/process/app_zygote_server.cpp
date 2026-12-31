#include "core/process/app_zygote.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/sys/sys.h"
#include "protocols/ipc_channel.h"

#include <dlfcn.h>
#include <glib.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <string>
#include <thread>

namespace {

  // Pango 1.50+ runs fontconfig jobs on one worker that waits on a GAsyncQueue (its thread data). fork() copies the queue but not the
  // thread, so the child starts the worker again with the same function and queue.
  GThreadFunc g_pangoWorkerFunc = nullptr;
  gpointer g_pangoWorkerData = nullptr;
  constexpr std::string_view kPangoWorker = "[pango] fontconfig";

  int threadCount() {
    int count = 0;
    for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator("/proc/self/task")) {
      ++count;
    }
    return count;
  }

  // The names of the threads besides the main one, so a refused preload says which library started them.
  std::string otherThreadNames() {
    std::string names;
    const std::string self = std::to_string(::getpid());
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/task")) {
      if (entry.path().filename() == self) {
        continue;
      }
      std::string name;
      std::getline(std::ifstream(entry.path() / "comm"), name);
      names += (names.empty() ? "" : ", ") + (name.empty() ? entry.path().filename().string() : name);
    }
    return names;
  }

  // A package upgrade replaces the zygote or libdesk; a child of the old version would load a newer app library.
  bool selfReplaced() {
    std::error_code ec;
    if (std::filesystem::read_symlink("/proc/self/exe", ec).native().ends_with(" (deleted)")) {
      return true;
    }
    std::ifstream maps("/proc/self/maps");
    for (std::string line; std::getline(maps, line);) {
      if (line.find("/libandromeda-") != std::string::npos && line.ends_with(" (deleted)")) {
        return true;
      }
    }
    return false;
  }

  [[noreturn]] void fail(const char* what) {
    std::fprintf(stderr, "zygote: %s: %s\n", what, std::strerror(errno));
    std::exit(1);
  }

} // namespace

// libandromeda-desk.so exports this symbol ahead of GLib in the load order, so Pango's call resolves here.
extern "C" __attribute__((visibility("default"))) GThread* g_thread_new(const gchar* name, GThreadFunc func, gpointer data) {
  using Fn = GThread* (*)(const gchar*, GThreadFunc, gpointer);
  static const auto real = reinterpret_cast<Fn>(dlsym(RTLD_NEXT, "g_thread_new"));
  if (name != nullptr && name == kPangoWorker) {
    g_pangoWorkerFunc = func;
    g_pangoWorkerData = data;
  }
  return real(name, func, data);
}

namespace process::zygote {

  Request serve(
      std::string_view appId, const std::function<void()>& preload, const std::function<bool(const Request&)>& accept
  ) {
    const auto path = socketPath(appId);
    sockaddr_un addr{};
    if (path.empty() || path.native().size() >= sizeof(addr.sun_path)) {
      errno = ENAMETOOLONG;
      fail("socket path");
    }
    if (preload) preload();
    // A preload that logs starts the log writer; a fork keeps only the calling thread.
    stopLogWriter();
    const int expectedThreads = g_pangoWorkerFunc != nullptr ? 2 : 1;
    // A joined thread stays in /proc/self/task until the kernel releases it, which takes longer on a loaded system.
    const auto settle = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (threadCount() > expectedThreads && std::chrono::steady_clock::now() < settle) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (threadCount() != expectedThreads) {
      std::fprintf(stderr, "zygote: preload left threads running: %s\n", otherThreadNames().c_str());
      throw UnsafePreload{};
    }

    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const int listener = ipc::listenUnix(path, SOCK_SEQPACKET, 16, 0600, ipc::Stale::Replace).release();
    if (listener < 0) {
      fail("listen");
    }
    struct sigaction reap{};
    reap.sa_handler = SIG_IGN;
    reap.sa_flags = SA_NOCLDWAIT;
    sigaction(SIGCHLD, &reap, nullptr);
    std::fprintf(stderr, "zygote: %.*s ready\n", static_cast<int>(appId.size()), appId.data());

    // The outcome of each recent launch by id, oldest first. A client asks for one only after its 1 s wait, and
    // connections are served in order, so 64 entries outlive any launch a client still waits for.
    struct LaunchRecord {
      std::string id;
      std::int32_t reply;
      ipc::Fd pidfd;
    };
    std::deque<LaunchRecord> outcomes;
    const auto record = [&outcomes](std::string id, std::int32_t reply, ipc::Fd pidfd = {}) -> const LaunchRecord& {
      if (outcomes.size() == 64) {
        outcomes.pop_front();
      }
      return outcomes.emplace_back(LaunchRecord{.id = std::move(id), .reply = reply, .pidfd = std::move(pidfd)});
    };
    // The reply with the child's pidfd, so the client names the child even after it exits and its pid is reused.
    const auto answer = [](int conn, const LaunchRecord* launch) {
      const std::int32_t reply = launch != nullptr ? launch->reply : 0;
      const std::string_view bytes(reinterpret_cast<const char*>(&reply), sizeof(reply));
      std::vector<int> fds;
      if (launch != nullptr && launch->pidfd) {
        fds.push_back(launch->pidfd.get());
      }
      (void)ipc::sendFds(conn, bytes, fds, std::chrono::steady_clock::now() + std::chrono::seconds(1));
    };
    std::array<char, 64 * 1024> buffer{};
    for (;;) {
      int conn = -1;
      if (auto peer = ipc::acceptPeer(listener, 0)) {
        conn = peer->conn.release();
      } else {
        // Nothing else wakes this loop, so it rests by sleeping.
        if (ipc::acceptShortage(errno)) {
          std::this_thread::sleep_for(ipc::kAcceptRest);
        }
        continue;
      }
      // One thread serves every launch: a client that connects and stays silent must not block the next one.
      const timeval timeout{.tv_sec = 1, .tv_usec = 0};
      setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
      setsockopt(conn, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
      const ssize_t size = recv(conn, buffer.data(), buffer.size(), 0);
      auto message = size > 0 ? decode(std::span(buffer.data(), static_cast<std::size_t>(size))) : std::nullopt;
      if (const auto* status = message ? std::get_if<StatusQuery>(&*message) : nullptr) {
        const auto found = std::ranges::find(outcomes, status->id, &LaunchRecord::id);
        answer(conn, found != outcomes.end() ? &*found : nullptr);
        close(conn);
        continue;
      }
      auto* request = message ? std::get_if<Request>(&*message) : nullptr;
      // A replaced zygote refuses before it exits, so the caller starts the app itself instead of dropping the launch.
      const bool replaced = request != nullptr && selfReplaced();
      if (request == nullptr || replaced || !accept(*request) || std::chrono::steady_clock::now() > request->deadline) {
        const std::int32_t refused = -1;
        if (request != nullptr) {
          record(request->id, refused);
        }
        send(conn, &refused, sizeof(refused), MSG_NOSIGNAL);
        close(conn);
        if (replaced) {
          std::fprintf(stderr, "zygote: replaced by an upgrade; exiting\n");
          std::exit(0);
        }
        continue;
      }
      // The child waits for EOF on gate until the pidfd is open: it cannot exit (and be reaped) before then.
      std::array<int, 2> gate{-1, -1};
      const pid_t pid = pipe2(gate.data(), O_CLOEXEC) == 0 ? fork() : -1;
      if (pid == 0) {
        close(gate[1]);
        char go = 0;
        while (read(gate[0], &go, 1) < 0 && errno == EINTR) {
        }
        close(gate[0]);
        close(listener);
        close(conn);
        sys::resetChildSignals();
        setsid();
        if (!request->workingDir.empty() && chdir(request->workingDir.c_str()) != 0) {
          std::perror("zygote: chdir");
        }
        if (!request->activationToken.empty()) {
          setenv("XDG_ACTIVATION_TOKEN", request->activationToken.c_str(), 1);
          setenv("DESKTOP_STARTUP_ID", request->activationToken.c_str(), 1);
        }
        for (const auto& variable : process::relayProxyEnv(request->relayProxy)) {
          setenv(variable.name.c_str(), variable.value->c_str(), 1);
        }
        if (g_pangoWorkerFunc != nullptr) {
          // The copied queue still counts the zygote's waiting worker, so its last unref would fail GLib's
          // waiting_threads check. This reference is never dropped; the queue lives until exit.
          g_async_queue_ref(static_cast<GAsyncQueue*>(g_pangoWorkerData));
          g_thread_unref(g_thread_new(kPangoWorker.data(), g_pangoWorkerFunc, g_pangoWorkerData));
        }
        return std::move(*request);
      }
      ipc::Fd pidfd(pid > 0 ? static_cast<int>(::syscall(SYS_pidfd_open, pid, 0U)) : -1);
      for (const int end : gate) {
        if (end >= 0) {
          close(end);
        }
      }
      answer(conn, &record(request->id, pid > 0 ? pid : -1, std::move(pidfd)));
      close(conn);
    }
  }

} // namespace process::zygote
