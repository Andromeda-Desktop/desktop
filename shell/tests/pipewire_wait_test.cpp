#include "core/deferred_call.h"
#include "core/files/directory_watcher.h"
#include "core/files/file_watcher.h"
#include "pipewire/pipewire_service.h"
#include "pipewire/wireplumber_mixer.h"
#include "tests/test_check.h"

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <poll.h>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// Run through private_pipewire.sh, for its settings and its stand-in card: a shell that starts before the sound server
// sets no timer, and has the outputs and the volume control once the server is there, and again after it is gone.
namespace {

  struct Shell {
    DirectoryWatcher dirs;
    FileWatcher files{dirs};
    PipeWireService service{&files};
    WirePlumberMixer mixer{[this] { return service.serverConnected(); }};

    Shell() { service.setWirePlumberMixer(&mixer); }

    // One turn of the main loop. True when nothing has set a timer.
    bool turn() {
      std::vector<pollfd> fds;
      const std::size_t dirsAt = dirs.addPollFds(fds);
      const std::size_t mixerAt = mixer.addPollFds(fds);
      const bool noTimer = service.pollTimeoutMs() < 0 && mixer.pollTimeoutMs() < 0;
      fds.push_back({.fd = service.fd(), .events = POLLIN, .revents = 0});
      fds.push_back({.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0});
      poll(fds.data(), fds.size(), 20);
      dirs.dispatch(fds, dirsAt);
      DeferredCall::drainWakeFd();
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
      service.dispatch();
      mixer.dispatch(fds, mixerAt);
      return noTimer;
    }

    template <typename Ready> bool turnUntil(Ready ready) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (std::chrono::steady_clock::now() < deadline) {
        const bool noTimer = turn();
        if (ready(noTimer)) {
          return true;
        }
      }
      return false;
    }

    bool waits() {
      return turnUntil([this](bool noTimer) { return noTimer && !service.serverConnected() && !mixer.ready(); });
    }
    bool works() {
      return turnUntil([this](bool) { return !service.state().sinks.empty() && mixer.ready(); });
    }
  };

  pid_t startServer() {
    pid_t pid = -1;
    std::string name = "pipewire";
    char* argv[] = {name.data(), nullptr};
    TEST_CHECK(posix_spawnp(&pid, "pipewire", nullptr, nullptr, argv, environ) == 0);
    return pid;
  }

  void stopServer(pid_t pid, int signal) {
    kill(pid, signal);
    waitpid(pid, nullptr, 0);
  }

} // namespace

int main() {
  // Not the running server's folder, and not there yet.
  const std::filesystem::path folder = std::filesystem::path(std::getenv("XDG_RUNTIME_DIR")) / "late";
  setenv("PIPEWIRE_RUNTIME_DIR", folder.c_str(), 1);

  Shell shell;
  TEST_CHECK(shell.waits());

  std::filesystem::create_directory(folder);
  pid_t server = startServer();
  TEST_CHECK(shell.works());

  // It ends in order and takes its socket along.
  stopServer(server, SIGTERM);
  TEST_CHECK(!std::filesystem::exists(folder / "pipewire-0"));
  TEST_CHECK(shell.waits());
  TEST_CHECK(shell.service.state().sinks.empty());
  server = startServer();
  TEST_CHECK(shell.works());

  // It dies and leaves a socket that refuses.
  stopServer(server, SIGKILL);
  TEST_CHECK(std::filesystem::exists(folder / "pipewire-0"));
  TEST_CHECK(shell.turnUntil([&](bool) { return !shell.service.serverConnected() && !shell.mixer.ready(); }));
  server = startServer();
  TEST_CHECK(shell.works());
  stopServer(server, SIGTERM);
  return 0;
}
