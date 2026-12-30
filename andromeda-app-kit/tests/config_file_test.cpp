#include "app/config_file.h"

#include "core/deferred_call.h"
#include "core/files/directory_watcher.h"
#include "protocols/async_file_writer.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <poll.h>
#include <print>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "config_file_test: {}", what);
      ++g_failures;
    }
  }

  std::string readAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream bytes;
    bytes << in.rdbuf();
    return std::move(bytes).str();
  }

  // One turn of the loop the app would run: deferred calls (write completions), then watcher events.
  void turn(DirectoryWatcher& dirs) {
    std::vector<pollfd> fds{{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0}};
    const std::size_t start = dirs.addPollFds(fds);
    ::poll(fds.data(), fds.size(), std::clamp(dirs.pollTimeoutMs(), 10, 50));
    DeferredCall::drainWakeFd();
    for (auto& fn : DeferredCall::takePending()) {
      fn();
    }
    dirs.dispatch(fds, start);
  }

  bool pumpUntil(DirectoryWatcher& dirs, const auto& done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      if (std::chrono::steady_clock::now() > until) {
        return false;
      }
      turn(dirs);
    }
    return true;
  }

  // Runs loop turns until a file made after everything so far is seen: inotify keeps order, so every earlier event
  // has been delivered by then.
  bool settle(DirectoryWatcher& dirs, const fs::path& folder) {
    static int n = 0;
    const std::string name = "sentinel-" + std::to_string(++n);
    bool seen = false;
    const auto id = dirs.watch(folder, [&](DirectoryWatcher::Event event, const std::string& file, const std::string&) {
      seen = seen || (event == DirectoryWatcher::Event::Written && file == name);
    });
    std::ofstream(folder / name) << "x";
    const bool ok = pumpUntil(dirs, [&] { return seen; });
    dirs.unwatch(id);
    return ok;
  }
} // namespace

TEST_MAIN(config_file) {
  char tmpl[] = "/tmp/desk-app-config-XXXXXX";
  const fs::path root = ::mkdtemp(tmpl);
  ::setenv("XDG_CONFIG_HOME", root.c_str(), 1);
  const fs::path folder = root / "andromeda";
  const fs::path file = folder / "probe.toml";

  DirectoryWatcher dirs;
  {
    ConfigFile config("probe", dirs);
    int changes = 0;
    const auto connection = config.changed().connect([&] { ++changes; });
    expect(config.path() == file, "the path is under XDG_CONFIG_HOME/andromeda");
    expect(!config.exists() && config.text().empty(), "a missing file has no text");

    // Another writer replaces the file, then rewrites it in place, then removes it.
    andromeda::writeFileReplacing(file, "a = 1\n");
    expect(pumpUntil(dirs, [&] { return changes == 1; }), "a replaced file is seen");
    expect(config.text() == "a = 1\n" && config.exists(), "the replaced text is read");

    std::ofstream(file, std::ios::trunc) << "a = 2\n";
    expect(pumpUntil(dirs, [&] { return config.text() == "a = 2\n"; }), "an in-place edit is seen");
    expect(settle(dirs, folder), "the edit settles");
    expect(changes == 2, "an in-place edit emits once, after its write completes");

    fs::remove(file);
    expect(pumpUntil(dirs, [&] { return !config.exists(); }), "a removed file is seen");
    expect(config.text().empty() && changes == 3, "a removed file empties the text and emits");
  }

  {
    // The writer thread is held, so file events arrive while the store's own write is still on its way.
    ConfigFile config("probe", dirs);
    int changes = 0;
    const auto connection = config.changed().connect([&] { ++changes; });
    std::promise<void> release;
    std::shared_future<void> gate = release.get_future().share();
    bool gateOpen = false;
    andromeda::runFileOpAsync([gate] { gate.wait(); return true; }, [&](bool) { gateOpen = true; });

    config.write("own = true\n");
    expect(config.text() == "own = true\n" && config.exists(), "write() updates text() at once");

    std::ofstream(file, std::ios::trunc) << "other = true\n";
    expect(settle(dirs, folder), "the other writer's event is delivered");
    expect(changes == 0, "an event while a write is pending is not an edit");
    expect(config.text() == "own = true\n", "the pending write's text stays");

    bool written = false;
    release.set_value();
    andromeda::runFileOpAsync([] { return true; }, [&](bool) { written = true; });
    expect(pumpUntil(dirs, [&] { return gateOpen && written; }), "the writer thread finishes");
    expect(settle(dirs, folder), "the write's own events are delivered");
    expect(readAll(file) == "own = true\n", "the write reached the disk");
    expect(config.text() == "own = true\n", "the text is the written text");
    expect(changes == 0, "the store's own write is not echoed as a change");

    // The same bytes written by another writer are not a change either.
    std::ofstream(file, std::ios::trunc) << "own = true\n";
    expect(settle(dirs, folder), "the same-bytes edit settles");
    expect(changes == 0, "an edit that leaves the text as it is emits nothing");

    // A later own write, with no write pending, settles the same way.
    config.write("mine = 1\n");
    expect(pumpUntil(dirs, [&] { return readAll(file) == "mine = 1\n"; }), "the second write reaches the disk");
    expect(settle(dirs, folder), "the second write settles");
    expect(changes == 0, "a second own write is not echoed");
  }

  std::error_code ec;
  fs::remove_all(root, ec);
  return g_failures == 0 ? 0 : 1;
}
