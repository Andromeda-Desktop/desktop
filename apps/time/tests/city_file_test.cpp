// The cities in time.toml, which people also edit by hand: a typing error there never costs the list (meson runs it
// under dbus-run-session, for the calendar service's bus).
#include "app/state_store.h"
#include "core/deferred_call.h"
#include "core/files/directory_watcher.h"
#include "dbus/session_bus.h"
#include "protocols/async_file_writer.h"
#include "time_data.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <print>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {
  int failures = 0;

  void expect(bool ok, const std::string& what) {
    if (!ok) {
      std::println(stderr, "city_file_test: {}", what);
      ++failures;
    }
  }

  std::string textOf(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream bytes;
    bytes << in.rdbuf();
    return std::move(bytes).str();
  }

  // Runs the loop until `done`, at most 5 s.
  bool pump(DirectoryWatcher& dirs, const auto& done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done() && std::chrono::steady_clock::now() < until) {
      std::vector<pollfd> fds{{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0}};
      const std::size_t start = dirs.addPollFds(fds);
      ::poll(fds.data(), fds.size(), 10);
      DeferredCall::drainWakeFd();
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
      dirs.dispatch(fds, start);
    }
    return done();
  }

  // Waits for the writes so far, and for those that their ends start.
  bool written(DirectoryWatcher& dirs) {
    bool ok = true;
    for (int turn = 0; turn < 2; ++turn) {
      bool done = false;
      andromeda::runFileOpAsync([] { return true; }, [&done](bool) { done = true; });
      ok = pump(dirs, [&] { return done; }) && ok;
    }
    return ok;
  }

  std::string names(const TimeData& data) {
    std::string out;
    for (const auto& city : data.cities()) {
      out += city.name + " ";
    }
    return out;
  }
} // namespace

int main() {
  char tmpl[] = "/tmp/time-cities-XXXXXX";
  const fs::path root = ::mkdtemp(tmpl);
  ::setenv("XDG_CONFIG_HOME", root.c_str(), 1);
  andromeda::setFileWriteDonePoster([](std::function<void()> fn) { DeferredCall::callLater(std::move(fn)); });
  const fs::path file = root / "andromeda" / "time.toml";
  const fs::path kept = root / "andromeda" / "time.toml.broken";
  fs::create_directories(file.parent_path());
  const std::string good = "[[city]]\nname = \"Tokyo\"\nzone = \"Asia/Tokyo\"\n[[city]]\nzone = \"Europe/London\"\n";
  const std::string broken = good + "[[city]\nzone = \"Asia/Dubai\"\n";
  const auto put = [&](const std::string& text) { std::ofstream(file) << text; };

  SessionBus bus;
  StateStore state(root / "state.json");
  const auto newYork = [](std::vector<time_rules::City> cities) {
    cities.push_back({.zone = "America/New_York", .name = "New York", .who = {}});
    return cities;
  };

  {
    put(good);
    DirectoryWatcher dirs;
    int changes = 0;
    TimeData data(bus, dirs, state, [&] { ++changes; });
    expect(names(data) == "Tokyo London ", "the cities are not read: " + names(data));

    // A typing error while the app runs: the list stays, and the file with the error is kept when the app writes.
    changes = 0;
    put(broken);
    expect(pump(dirs, [&] { return changes > 0; }), "the edit is not seen");
    expect(names(data) == "Tokyo London ", "a typing error empties the list: " + names(data));
    data.setCities(newYork(data.cities()));
    expect(pump(dirs, [&] { return textOf(file).contains("New York"); }), "the new city is not written");
    expect(textOf(file).contains("Asia/Tokyo"), "the other cities are not written");
    expect(textOf(kept) == broken, "the text with the error is not kept");
    expect(names(data) == "Tokyo London New York ", "the list is not the new one: " + names(data));

    // With nothing left out, a write keeps no copy.
    fs::remove(kept);
    data.setCities({data.cities().front()});
    expect(pump(dirs, [&] { return !textOf(file).contains("New York"); }), "a second change is not written");
    expect(!fs::exists(kept), "a file without errors is kept as .broken");
  }
  if (::geteuid() != 0) {
    // The app starts with the error in place, and the copy cannot be made: the file stays, and so does the new list.
    put(broken);
    DirectoryWatcher dirs;
    TimeData data(bus, dirs, state, [] {});
    fs::permissions(file.parent_path(), fs::perms::owner_read | fs::perms::owner_exec);
    data.setCities(newYork(data.cities()));
    expect(written(dirs), "the writes do not end");
    expect(textOf(file) == broken, "a file that cannot be kept is overwritten");
    // Nothing could be read from that file, so the list holds the one added city.
    expect(names(data) == "New York ", "the new list is dropped: " + names(data));
    fs::permissions(file.parent_path(), fs::perms::owner_all);
    data.setCities(data.cities());
    expect(pump(dirs, [&] { return textOf(file).contains("New York"); }), "a later change is not written");
    expect(textOf(kept) == broken, "the text with the error is not kept later");
    fs::remove(kept);
  }
  {
    // A zone that this computer does not know is left out of the list, not out of what is kept.
    const std::string strange = good + "[[city]]\nzone = \"Mars/Base\"\nwho = \"Sam\"\n";
    put(strange);
    DirectoryWatcher dirs;
    TimeData data(bus, dirs, state, [] {});
    data.setCities(newYork(data.cities()));
    expect(pump(dirs, [&] { return textOf(file).contains("New York"); }), "a city is not written beside a strange one");
    expect(textOf(kept) == strange, "the strange city is not kept");
  }

  fs::remove_all(root);
  if (failures == 0) {
    std::println("city_file_test: all passed");
  }
  return failures == 0 ? 0 : 1;
}
