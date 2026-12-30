#include "config/config.h"
#include "core/fd_watch.h"
#include "core/poll_loop.h"
#include "dbus/dbus.h"
#include "dbus/screencast.h"
#include "pipewire/pipewire.h"
#include "protocols/crash_capture.h"
#include "release_version.h"
#include "andromeda/ipc.h"
#include "wayland/wayland.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <exception>
#include <poll.h>
#include <sys/signalfd.h>
#include <unistd.h>

namespace {

  // xdg-desktop-portal-andromeda.service does not start the portal again on this one: the next request over D-Bus does.
  constexpr int kDisplayGoneExitCode = 75;

} // namespace

int main(int argc, char** argv) {
  andromeda::crash::install("xdg-desktop-portal-andromeda", ANDROMEDA_RELEASE);
  try {
    for (int i = 1; i < argc; i += 2) {
      if (std::strcmp(argv[i], "--trust-shell") != 0 || i + 1 == argc) {
        std::fprintf(stderr, "usage: %s [--trust-shell PATH]...\n", argv[0]);
        return 2;
      }
      xdpu::trustShell(argv[i + 1]);
    }

    // Library worker threads must inherit the termination signal mask.
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &mask, nullptr) < 0) {
      std::fprintf(stderr, "main: sigprocmask failed: %s\n", std::strerror(errno));
      return 1;
    }

    PollLoop loop;
    auto config = xdpu::loadConfig();

    xdpu::WaylandContext wayland(loop);
    if (!wayland.connected()) {
      return wayland.displayGone() ? kDisplayGoneExitCode : 1;
    }
    xdpu::PipeWireContext pipewire(loop);
    xdpu::DbusPortal portal(loop, config, wayland, pipewire);
    xdpu::AndromedaIpc andromedaIpc(
        loop, [&portal](const xdpu::ScreenCastCommand& command) { portal.onScreenCastCommand(command); },
        [&portal](const std::optional<std::string>& identifier) { portal.onFocusedWindowChanged(identifier); },
        [&portal](const std::optional<std::string>& output) { portal.onFocusedOutputChanged(output); },
        [&wayland](std::set<std::string> identifiers) { wayland.setCaptureBlocked(std::move(identifiers)); }
    );
    portal.setScreenCastActiveHandler([&andromedaIpc](bool active) { andromedaIpc.setScreenCastActive(active); });

    xdpu::ConfigWatcher watcher(loop, [&](const auto& oldCfg, const auto& newCfg) {
      config = newCfg;
      portal.onConfigChanged(oldCfg, newCfg);
    });

    const int sigFd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    if (sigFd < 0) {
      std::fprintf(stderr, "main: signalfd failed: %s\n", std::strerror(errno));
      return 1;
    }

    FdWatch sigWatch(loop, sigFd, POLLIN, [&](short) {
      signalfd_siginfo info{};
      while (true) {
        const ssize_t size = read(sigFd, &info, sizeof(info));
        if (size == static_cast<ssize_t>(sizeof(info))) {
          loop.quit();
          continue;
        }
        if (size < 0 && errno == EINTR) {
          continue;
        }
        if (size < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
          std::fprintf(stderr, "main: signalfd read failed: %s\n", std::strerror(errno));
        }
        break;
      }
      loop.quit();
    });

    loop.run();
    close(sigFd);
    if (wayland.connected()) {
      return 0;
    }
    return wayland.displayGone() ? kDisplayGoneExitCode : 1;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "main: fatal error: %s\n", error.what());
    return 1;
  }
}
