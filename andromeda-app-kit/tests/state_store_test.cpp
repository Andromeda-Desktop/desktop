#include "app/state_store.h"

#include "core/timer_manager.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <print>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "state_store_test: {}", what);
      ++g_failures;
    }
  }
} // namespace

TEST_MAIN(state_store) {
  char tmpl[] = "/tmp/desk-app-state-XXXXXX";
  const std::filesystem::path dir = ::mkdtemp(tmpl);
  ::setenv("XDG_STATE_HOME", dir.c_str(), 1);
  const std::filesystem::path file = StateStore::pathFor("dev.andromeda.Test");
  expect(file == dir / "andromeda/dev.andromeda.Test/state.json", "path is under XDG_STATE_HOME/andromeda/<app-id>");

  {
    StateStore store(file);
    store.load();
    expect(store.data().empty(), "a missing file loads as empty state");
    store.set("/window/main/width", 812);
    store.set("/window/main/maximized", true);
    expect(store.dirty(), "a change marks the store dirty");
    expect(store.flush(), "flush writes the file");
    expect(!std::filesystem::exists(file.string() + ".tmp"), "no temp file stays after a write");
  }
  {
    StateStore store(file);
    store.load();
    expect(store.get<int>("/window/main/width", 0) == 812, "a saved value loads back");
    expect(store.get<bool>("/window/main/maximized", false), "a saved bool loads back");
    expect(store.get<int>("/window/other/width", 7) == 7, "an absent key gives the fallback");
    expect(store.get<std::string>("/window/main/width", "x") == "x", "a value of another type gives the fallback");
    store.set("/window/main/width", 812);
    expect(!store.dirty(), "setting the same value is no change");
  }
  {
    // A second instance forwards to the first and never loads the state.
    StateStore unloaded(file);
    expect(unloaded.flush(), "a flush with no change succeeds");
    StateStore store(file);
    store.load();
    expect(store.get<int>("/window/main/width", 0) == 812, "a flush with no change keeps the saved state");
  }
  {
    // The destructor writes a pending change, as when the window closes before the save delay.
    StateStore store(file);
    store.load();
    store.set("/sample/clicks", 3);
  }
  {
    StateStore store(file);
    store.load();
    expect(store.get<int>("/sample/clicks", 0) == 3, "a pending change is written on destruction");
  }
  {
    std::ofstream(file) << "{ not json";
    StateStore store(file);
    store.load();
    expect(store.data().empty(), "a corrupt file loads as empty state");
    expect(std::filesystem::exists(file.string() + ".bad"), "a corrupt file is kept as .bad");
  }

  {
    // A timed save that fails is retried, so the change reaches disk without a later set().
    const std::filesystem::path blocked = dir / "blocked";
    std::ofstream(blocked) << "";
    StateStore store(blocked / "state.json");
    store.set("/retry", 1);
    const auto pump = [](std::chrono::milliseconds span, auto done) {
      const auto end = std::chrono::steady_clock::now() + span;
      while (!done() && std::chrono::steady_clock::now() < end) {
        TimerManager::instance().tick();
        ::usleep(10'000);
      }
    };
    pump(std::chrono::milliseconds(700), [] { return false; });
    expect(store.dirty(), "a save into a blocked directory fails and stays dirty");
    std::filesystem::remove(blocked);
    pump(std::chrono::seconds(5), [&] { return !store.dirty(); });
    expect(!store.dirty() && std::filesystem::exists(blocked / "state.json"), "a failed timed save is retried");
  }

  {
    // A pipe at the temp path holds the write in open() until a reader comes, as a disk that does not answer.
    const std::filesystem::path stuck = dir / "stuck" / "state.json";
    std::filesystem::create_directories(stuck.parent_path());
    const std::string tmp = stuck.string() + ".tmp";
    ::mkfifo(tmp.c_str(), 0600);
    std::mutex mutex;
    std::condition_variable cv;
    bool release = false;
    std::thread reader([&] {
      {
        std::unique_lock lock(mutex);
        cv.wait_for(lock, std::chrono::seconds(3), [&] { return release; });
      }
      const int fd = ::open(tmp.c_str(), O_RDONLY | O_CLOEXEC);
      char buf[256];
      while (fd >= 0 && ::read(fd, buf, sizeof buf) > 0) {
      }
      ::close(fd);
    });
    StateStore store(stuck);
    store.set("/stuck", 1);
    auto longest = std::chrono::steady_clock::duration::zero();
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(700);
    while (std::chrono::steady_clock::now() < end) {
      const auto start = std::chrono::steady_clock::now();
      TimerManager::instance().tick();
      longest = std::max(longest, std::chrono::steady_clock::now() - start);
      ::usleep(10'000);
    }
    expect(longest < std::chrono::milliseconds(250), "a timed save leaves the loop running while the disk is stuck");
    expect(store.dirty(), "a save the disk has not taken stays dirty");
    {
      const std::scoped_lock lock(mutex);
      release = true;
    }
    cv.notify_one();
    reader.join();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (store.dirty() && std::chrono::steady_clock::now() < until) {
      TimerManager::instance().tick();
      ::usleep(10'000);
    }
    expect(!store.dirty() && std::filesystem::is_regular_file(stuck), "the save lands once the disk answers");
  }
  {
    StateStore store(dir / "stuck" / "state.json");
    store.load();
    expect(store.get<int>("/stuck", 0) == 1, "the change from the stuck save loads back");
  }

  std::filesystem::remove_all(dir);
  return g_failures == 0 ? 0 : 1;
}
