// A dmenu client gets its answer when the launcher cannot open, and the script's list does not wait for the next open.

#include "core/deferred_call.h"
#include "core/timer_manager.h"
#include "launcher/dmenu_ipc.h"
#include "launcher/dmenu_socket_path.h"
#include "launcher/launcher_provider.h"
#include "protocols/ipc_channel.h"
#include "shell/launcher/launcher_panel.h"
#include "shell/panel/panel_manager.h"
#include "tests/launcher_panel_test_access.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <poll.h>
#include <string>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <vector>

class LauncherPanelTestAccess::Dmenu {
public:
  static bool scoped(const LauncherPanel& panel) { return !panel.m_scopedProviderId.empty(); }
};

TEST_MAIN(dmenu_ipc) {
  using Clock = std::chrono::steady_clock;
  const auto home = std::filesystem::temp_directory_path() / ("dmenu-ipc-" + std::to_string(::getpid()));
  std::filesystem::create_directories(home);
  for (const char* name : {"ANDROMEDA_CONFIG_HOME", "ANDROMEDA_STATE_HOME", "HOME", "XDG_RUNTIME_DIR"}) {
    ::setenv(name, home.c_str(), 1);
  }
  ::setenv("WAYLAND_DISPLAY", "dmenu-test", 1);
  {
    // The launcher is not registered with the panel manager, so its open is refused.
    PanelManager manager;
    LauncherPanel launcher(nullptr, nullptr, nullptr);
    DmenuIpcService service;
    PollSource& source = service;
    service.setLauncher({
        .addProvider = [&launcher](auto provider) { launcher.addProvider(std::move(provider)); },
        .setScopedProvider = [&launcher](auto id, auto placeholder) { launcher.setScopedProvider(id, placeholder); },
        .clearProvidersWithIdPrefix = [&launcher](auto prefix) { launcher.clearProvidersWithIdPrefix(prefix); },
        .isOpen = [&manager] { return manager.isOpenPanel("launcher"); },
        .open = [&manager] { manager.openPanel("launcher", PanelOpenRequest{}); },
    });
    TEST_CHECK(service.start());

    const auto path = andromeda::launcher::resolveDmenuSocketPath().path;
    const auto end = Clock::now() + std::chrono::seconds(10);
    const ipc::Fd client = ipc::connectTo(path, end);
    TEST_CHECK(static_cast<bool>(client));
    TEST_CHECK(ipc::writeAll(client.get(), "Pick\none\ntwo\n", end));
    TEST_CHECK(::shutdown(client.get(), SHUT_WR) == 0);

    // Out of descriptors, the client stays queued: the server stops watching for it, then takes it.
    const auto turn = [&source] {
      std::vector<pollfd> fds;
      const auto start = source.addPollFds(fds);
      const int ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 0);
      source.dispatch(fds, start);
      return ready;
    };
    rlimit normal{};
    TEST_CHECK(::getrlimit(RLIMIT_NOFILE, &normal) == 0);
    const int lowest = ::dup(0);
    ::close(lowest);
    const rlimit none{.rlim_cur = static_cast<rlim_t>(lowest), .rlim_max = normal.rlim_max};
    TEST_CHECK(::setrlimit(RLIMIT_NOFILE, &none) == 0);
    TEST_CHECK(turn() == 1);
    TEST_CHECK(turn() == 0);
    TEST_CHECK(::setrlimit(RLIMIT_NOFILE, &normal) == 0);
    TimerManager::instance().tickAt(Clock::now() + ipc::kAcceptRest);

    bool scoped = false;
    bool answered = false;
    while (!answered && Clock::now() < end) {
      std::vector<pollfd> fds;
      const auto start = source.addPollFds(fds);
      (void)::poll(fds.data(), static_cast<nfds_t>(fds.size()), 20);
      source.dispatch(fds, start);
      TimerManager::instance().tick();
      scoped = scoped || LauncherPanelTestAccess::Dmenu::scoped(launcher);
      char byte = 0;
      answered = ::recv(client.get(), &byte, 1, MSG_DONTWAIT) == 0;
    }
    TEST_CHECK(scoped);
    TEST_CHECK(answered);
    for (auto& call : DeferredCall::takePending()) {
      call();
    }
    TEST_CHECK(!LauncherPanelTestAccess::Dmenu::scoped(launcher));
  }
  std::error_code ignored;
  std::filesystem::remove_all(home, ignored);
  return 0;
}
