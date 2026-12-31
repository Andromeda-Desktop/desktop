#include "app/state_store.h"

#include "core/deferred_call.h"
#include "core/timer_manager.h"
#include "protocols/async_file_writer.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <print>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>

namespace {
  int g_failures = 0;
  std::mutex g_diskMutex;
  std::condition_variable g_diskAnswers;
  bool g_diskStuck = false;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "state_store_test: {}", what);
      ++g_failures;
    }
  }

  std::string textOf(const std::filesystem::path& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), {});
  }
} // namespace

// A disk that does not answer: the flush of a write waits while it is stuck.
extern "C" int fsync(int fd) {
  {
    std::unique_lock lock(g_diskMutex);
    g_diskAnswers.wait_for(lock, std::chrono::seconds(3), [] { return !g_diskStuck; });
  }
  return static_cast<int>(::syscall(SYS_fsync, fd));
}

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
    expect(std::distance(std::filesystem::directory_iterator(file.parent_path()), {}) == 1,
           "no temp file stays after a write");
  }
  {
    // A link stays and its target is written, under a temporary name that no other writer uses.
    const std::filesystem::path linked = dir / "linked" / "state.json";
    std::filesystem::create_directories(linked.parent_path());
    std::ofstream(dir / "linked" / "real.json") << "{}";
    std::filesystem::create_symlink("real.json", linked);
    std::ofstream(linked.string() + ".tmp") << "another writer's";
    StateStore store(linked);
    store.load();
    store.set("/linked", 1);
    expect(store.flush(), "a change behind a link is written");
    expect(std::filesystem::is_symlink(linked), "the link is replaced by a file");
    expect(textOf(dir / "linked" / "real.json").contains("linked"), "the target is not written");
    expect(textOf(linked.string() + ".tmp") == "another writer's", "a file of another writer is overwritten");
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
    expect(!std::filesystem::exists(file.string() + ".broken"), "reading alone keeps no copy");
    store.set("/sample/clicks", 4);
    expect(store.flush(), "a change after a corrupt file is written");
    std::ifstream kept(file.string() + ".broken");
    expect(std::string(std::istreambuf_iterator<char>(kept), {}) == "{ not json", "the corrupt file is kept");
    StateStore again(file);
    again.load();
    expect(again.get<int>("/sample/clicks", 0) == 4, "the new state loads back");
  }
  {
    // One the app loads and does not understand, such as of a newer version.
    const std::filesystem::path newer = dir / "newer" / "state.json";
    std::filesystem::create_directories(newer.parent_path());
    std::ofstream(newer) << R"({"queue":{"version":2}})";
    StateStore store(newer);
    store.load();
    store.damaged("of a newer version");
    store.set("/queue", {{"version", 1}});
    expect(store.flush(), "a change after it is written");
    expect(textOf(newer.string() + ".broken") == R"({"queue":{"version":2}})", "the newer file is kept");
  }
  {
    // Clearing leaves no copy of an older file, and a damaged one is replaced, not kept.
    const std::filesystem::path cleared = dir / "cleared" / "state.json";
    std::filesystem::create_directories(cleared.parent_path());
    std::ofstream(cleared) << "{ secret";
    std::ofstream(cleared.string() + ".bad") << "secret";
    std::ofstream(cleared.string() + ".broken") << "secret";
    StateStore store(cleared);
    store.load();
    store.removeCopies();
    expect(store.flush(), "a cleared state is written");
    bool removed = false;
    andromeda::runFileOpAsync([] { return true; }, [&removed](bool) { removed = true; });
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!removed && std::chrono::steady_clock::now() < end) {
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
      std::this_thread::yield();
    }
    expect(removed && std::distance(std::filesystem::directory_iterator(cleared.parent_path()), {}) == 1,
           "a copy of the old state stays");
    expect(textOf(cleared) == "{}\n", "the damaged file is not replaced");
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
    const std::filesystem::path stuck = dir / "stuck" / "state.json";
    {
      const std::scoped_lock lock(g_diskMutex);
      g_diskStuck = true;
    }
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
      const std::scoped_lock lock(g_diskMutex);
      g_diskStuck = false;
    }
    g_diskAnswers.notify_all();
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
