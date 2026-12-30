#include "app/settings_file.h"

#include "core/deferred_call.h"
#include "core/files/directory_watcher.h"
#include "protocols/async_file_writer.h"
#include "tests/test_main.h"

#include <algorithm>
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
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "settings_file_test: {}", what);
      ++g_failures;
    }
  }

  // The schema of the probe: one word; "bad" is a file with an error.
  struct Probe {
    std::string word = "default";
  };
  std::variant<Probe, SettingsFileError> parseProbe(std::string_view text) {
    if (text == "bad") {
      return SettingsFileError{"bad", 1};
    }
    return Probe{std::string(text)};
  }
  std::string writeProbe(const Probe& probe, std::string_view /*previous*/) { return probe.word; }

  using ProbeFile = SettingsFile<Probe>;

  std::string readAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream bytes;
    bytes << in.rdbuf();
    return std::move(bytes).str();
  }

  // One turn of the loop the app would run: deferred calls (write completions), then watcher events.
  bool pumpUntil(DirectoryWatcher& dirs, const auto& done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      if (std::chrono::steady_clock::now() > until) {
        return false;
      }
      std::vector<pollfd> fds{{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0}};
      const std::size_t start = dirs.addPollFds(fds);
      ::poll(fds.data(), fds.size(), std::clamp(dirs.pollTimeoutMs(), 10, 50));
      DeferredCall::drainWakeFd();
      for (auto& fn : DeferredCall::takePending()) {
        fn();
      }
      dirs.dispatch(fds, start);
    }
    return true;
  }
} // namespace

TEST_MAIN(settings_file) {
  char tmpl[] = "/tmp/desk-app-settings-XXXXXX";
  const fs::path root = ::mkdtemp(tmpl);
  ::setenv("XDG_CONFIG_HOME", root.c_str(), 1);
  const fs::path file = root / "andromeda" / "probe.toml";
  const auto oldWord = [](const StateStore& state) { return state.get<std::string>("/probe/word", ""); };

  DirectoryWatcher dirs;
  {
    StateStore state(root / "state.json");
    state.set("/probe/word", "kept");
    state.set("/probe/other", 1);
    ProbeFile settings("probe", dirs, parseProbe, writeProbe);
    int changes = 0;
    int edits = 0;
    const auto changed = settings.changed().connect([&] { ++changes; });
    std::string wordBefore;
    const auto edited = settings.edited().connect([&](const Probe& before) {
      ++edits;
      wordBefore = before.word;
    });

    settings.adopt(state, {"/probe/word"}, Probe{"kept"});
    expect(settings.settings().word == "kept", "the old value is in use at once");
    expect(oldWord(state) == "kept", "the state keeps the value until the file is on disk");
    expect(pumpUntil(dirs, [&] { return oldWord(state).empty(); }), "the old key leaves the state");
    expect(readAll(file) == "kept", "the file holds the old value");
    expect(state.get<int>("/probe/other", 0) == 1, "other keys stay in the state");
    expect(edits == 0, "the move is not an outside edit");

    andromeda::writeFileReplacing(file, "outside");
    expect(pumpUntil(dirs, [&] { return settings.settings().word == "outside"; }), "an outside edit is applied");
    expect(changes == 2 && edits == 1, "an outside edit emits changed() and edited()");
    expect(wordBefore == "kept", "edited() carries the settings before the edit");
    expect(readAll(file) == "outside", "an outside edit is not written back");

    andromeda::writeFileReplacing(file, "bad");
    expect(pumpUntil(dirs, [&] { return std::holds_alternative<ProbeFile::Invalid>(settings.state()); }),
           "a bad file is reported");
    expect(settings.settings().word == "outside", "a bad file keeps the last good values");
    expect(edits == 1, "a bad file applies nothing");
    settings.update(Probe{"held"});
    expect(settings.settings().word == "held", "a change over a bad file is in use");

    andromeda::writeFileReplacing(file, "fixed");
    expect(pumpUntil(dirs, [&] { return settings.settings().word == "fixed"; }), "the fixed file applies");
    expect(readAll(file) == "fixed", "a bad file was never written over");

    settings.update(Probe{"own"});
    expect(pumpUntil(dirs, [&] { return readAll(file) == "own"; }), "update() writes the file");
    expect(edits == 2, "update() is not an outside edit");
  }

  {
    StateStore state(root / "state.json");
    state.set("/probe/word", "stale");
    ProbeFile settings("probe", dirs, parseProbe, writeProbe);
    settings.adopt(state, {"/probe/word"}, Probe{"stale"});
    expect(settings.settings().word == "own", "an existing file wins over the old value");
    expect(oldWord(state).empty(), "the old key leaves the state when the file exists");
    state.flush();
    expect(readAll(file) == "own", "the existing file is left alone");
  }

  std::error_code ec;
  fs::remove_all(root, ec);
  return g_failures == 0 ? 0 : 1;
}
