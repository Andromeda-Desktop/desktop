#include "system/desktop_file_consent.h"

#include "protocols/async_file_writer.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <thread>
#include <unistd.h>

namespace {

  namespace fs = std::filesystem;

  void writeEntry(const fs::path& path, std::string_view name, std::string_view exec) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << "[Desktop Entry]\nType=Application\nName=" << name << "\nIcon=application-pdf\nExec=" << exec
                        << "\n";
  }

} // namespace

TEST_MAIN(desktop_file_consent) {
  char pattern[] = "/tmp/desktop-file-consent-XXXXXX";
  const fs::path root = mkdtemp(pattern);
  setenv("HOME", root.c_str(), 1);
  setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
  setenv("XDG_DATA_DIRS", (root / "system").c_str(), 1);
  setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
  const fs::path desktop = root / "Desktop";
  const fs::path installed = root / "system" / "applications";
  writeEntry(installed / "editor.desktop", "Editor", "editor %U");

  // A downloaded file that looks like a document, its executable bit kept by the archive.
  const fs::path download = desktop / "Invoice.desktop";
  writeEntry(download, "Invoice.pdf", "sh -c true");
  fs::permissions(download, fs::perms::owner_all);
  TEST_CHECK(!desktop_file_consent::allowed(download));

  // Its name is an installed app's, its command is not.
  const fs::path posing = desktop / "editor.desktop";
  writeEntry(posing, "Editor", "sh -c true");
  TEST_CHECK(!desktop_file_consent::allowed(posing));

  writeEntry(posing, "My editor", "editor %U");
  TEST_CHECK(desktop_file_consent::allowed(posing));

  const fs::path link = desktop / "link.desktop";
  fs::create_symlink(installed / "editor.desktop", link);
  TEST_CHECK(desktop_file_consent::allowed(link));
  const fs::path stray = desktop / "stray.desktop";
  fs::create_symlink(download, stray);
  TEST_CHECK(!desktop_file_consent::allowed(stray));

  // Allowed is this content, also under another name, and no other.
  const auto key = desktop_file_consent::contentKey(download);
  TEST_CHECK(key.has_value());
  desktop_file_consent::allow(*key);
  TEST_CHECK(desktop_file_consent::allowed(download));
  while (andromeda::pendingFileText(root / "state" / "andromeda" / "allowed-desktop-files").has_value()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  TEST_CHECK(desktop_file_consent::allowed(download));
  fs::rename(download, desktop / "Renamed.desktop");
  TEST_CHECK(desktop_file_consent::allowed(desktop / "Renamed.desktop"));
  writeEntry(desktop / "Renamed.desktop", "Invoice.pdf", "sh -c false");
  TEST_CHECK(!desktop_file_consent::allowed(desktop / "Renamed.desktop"));

  TEST_CHECK(!desktop_file_consent::allowed(desktop / "missing.desktop"));
  fs::remove_all(root);
  return 0;
}
