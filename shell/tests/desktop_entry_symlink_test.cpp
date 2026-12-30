#include "app_catalog/desktop_entry.h"
#include "core/files/directory_watcher.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "tests/test_deferred.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

  namespace fs = std::filesystem;

  void writeEntry(const fs::path& path, std::string_view name, std::string_view more = {}) {
    std::ofstream entry(path);
    entry << "[Desktop Entry]\nType=Application\nName=" << name << "\nExec=true\n" << more;
  }

  std::size_t countId(const std::vector<DesktopEntry>& entries, std::string_view id) {
    std::size_t count = 0;
    for (const auto& entry : entries) {
      if (entry.id == id) {
        ++count;
      }
    }
    return count;
  }

  std::string nameOf(const std::vector<DesktopEntry>& entries, std::string_view id) {
    for (const auto& entry : entries) {
      if (entry.id == id) {
        return entry.name;
      }
    }
    return {};
  }

  // One write sends several events and each may rescan on the SharedWorker, the first ones before the content is there.
  bool waitForName(DirectoryWatcher& dirs, std::string_view id, std::string_view name) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (nameOf(desktopEntries(), id) != name) {
      const auto left =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      if (left.count() <= 0) {
        return false;
      }
      pollfd fds[] = {
          {.fd = dirs.fd(), .events = POLLIN, .revents = 0},
          {.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0},
      };
      poll(fds, 2, static_cast<int>(left.count()));
      if (fds[0].revents != 0) {
        dirs.processEvents();
      }
      (void)runDeferredOnce(std::chrono::milliseconds(0));
    }
    return true;
  }

} // namespace

TEST_MAIN(desktop_entry_symlink) {
  const fs::path root = fs::temp_directory_path() / ("noctalia-desktop-entry-symlink-" + std::to_string(getpid()));
  const fs::path applications = root / "data/applications";
  const fs::path elsewhere = root / "elsewhere";
  fs::create_directories(applications / "nested");
  fs::create_directories(elsewhere / "deeper");

  writeEntry(applications / "symlink-probe-plain.desktop", "Plain Probe");
  writeEntry(applications / "nested/symlink-probe-nested.desktop", "Nested Probe");
  writeEntry(elsewhere / "symlink-probe-linked.desktop", "Linked Probe");
  writeEntry(applications / "dev.noctalia.Noctalia.desktop", "Settings");
  writeEntry(applications / "dev.andromeda.Settings.desktop", "Settings");
  writeEntry(applications / "dev.noctalia.Noctalia.Annotator.desktop", "Annotator");

  writeEntry(applications / "tryexec-probe-path.desktop", "Path Probe", "TryExec=/bin/sh\n");
  writeEntry(applications / "tryexec-probe-name.desktop", "Name Probe", "TryExec=sh\n");
  writeEntry(applications / "tryexec-probe-gone.desktop", "Gone Probe", "TryExec=/nonexistent/program\n");
  writeEntry(applications / "tryexec-probe-unknown.desktop", "Unknown Probe", "TryExec=no-such-program-here\n");

  fs::create_directory_symlink(elsewhere, applications / "linked");
  fs::create_directory_symlink(elsewhere, applications / "linked-again");
  fs::create_directory_symlink(applications, applications / "cycle");
  fs::create_directory_symlink(applications / "missing", applications / "broken");

  setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
  setenv("XDG_DATA_DIRS", (root / "empty").c_str(), 1);

  const auto entries = scanDesktopEntries();

  TEST_CHECK(countId(entries, "symlink-probe-plain") == 1);
  TEST_CHECK(countId(entries, "symlink-probe-nested") == 1);
  TEST_CHECK(countId(entries, "symlink-probe-linked") == 1);
  // An entry whose program is not installed cannot open anything, so it is not listed.
  TEST_CHECK(countId(entries, "tryexec-probe-path") == 1);
  TEST_CHECK(countId(entries, "tryexec-probe-name") == 1);
  TEST_CHECK(countId(entries, "tryexec-probe-gone") == 0);
  TEST_CHECK(countId(entries, "tryexec-probe-unknown") == 0);
  // A renamed entry gives way to its new name, and stays while that one is not installed.
  TEST_CHECK(countId(entries, "dev.andromeda.Settings") == 1);
  TEST_CHECK(countId(entries, "dev.noctalia.Noctalia") == 0);
  // The scan always reads /usr/share, where an installed desktop has the new name.
  const std::size_t installed = countId(entries, "dev.andromeda.Annotator");
  TEST_CHECK(countId(entries, "dev.noctalia.Noctalia.Annotator") + installed == 1);

  DirectoryWatcher dirs;
  std::optional<DesktopEntryWatch> watch(std::in_place, dirs);
  const auto initialVersion = desktopEntriesVersion();

  writeEntry(elsewhere / "symlink-probe-added.desktop", "Added Probe");
  TEST_CHECK(waitForName(dirs, "symlink-probe-added", "Added Probe"));
  const auto addedVersion = desktopEntriesVersion();
  TEST_CHECK(addedVersion > initialVersion);
  TEST_CHECK(countId(desktopEntries(), "symlink-probe-added") == 1);

  writeEntry(elsewhere / "deeper/symlink-probe-deeper.desktop", "Deeper Probe");
  TEST_CHECK(waitForName(dirs, "symlink-probe-deeper", "Deeper Probe"));
  const auto deeperVersion = desktopEntriesVersion();
  TEST_CHECK(deeperVersion > addedVersion);
  TEST_CHECK(countId(desktopEntries(), "symlink-probe-deeper") == 1);

  writeEntry(elsewhere / "deeper/symlink-probe-deeper.desktop", "Renamed Probe");
  TEST_CHECK(waitForName(dirs, "symlink-probe-deeper", "Renamed Probe"));
  TEST_CHECK(desktopEntriesVersion() > deeperVersion);

  std::error_code ec;
  watch.reset();
  fs::remove_all(root, ec);
  return 0;
}
