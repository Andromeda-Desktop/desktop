#include "files_settings.h"

#include "core/files/directory_watcher.h"
#include "protocols/async_file_writer.h"
#include "protocols/settings_defaults_check.h"
#include "protocols/settings_scopes_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <semaphore>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "files_settings_test: {}", what);
      ++g_failures;
    }
  }

  // The settings the first process to start takes from both state files.
  FilesSettings adopted(const fs::path& root, std::string_view own, std::string_view other, bool picker) {
    fs::remove_all(root / "andromeda");
    std::ofstream(root / "own.json") << own;
    std::ofstream(root / "other.json") << other;
    DirectoryWatcher dirs;
    StateStore state(root / "own.json");
    state.load();
    FilesSettingsFile file("files", dirs, files_settings::parse, files_settings::write);
    files_settings::adoptState(file, state, root / "other.json", picker);
    // The queue keeps its order: past this, no write reaches the folder any more.
    std::binary_semaphore written(0);
    andromeda::runFileOpAsync([&written] {
      written.release();
      return true;
    });
    written.acquire();
    return file.settings();
  }
} // namespace

TEST_MAIN(files_settings) {
  const std::string scopes = settings_scopes::problems(argc > 1 ? argv[1] : "", "files", files_settings::write({}, ""));
  expect(scopes.empty(), scopes.c_str());
  const std::string installed =
      settings_defaults::problems(argc > 2 ? argv[2] : "", files_settings::write({}, ""), files_settings::parse);
  expect(installed.empty(), installed.c_str());

  char tmpl[] = "/tmp/files-settings-XXXXXX";
  const fs::path root = ::mkdtemp(tmpl);
  ::setenv("XDG_CONFIG_HOME", root.c_str(), 1);

  constexpr std::string_view kBrowser = R"({"files":{"show_details":false}})";
  constexpr std::string_view kPicker = R"({"files":{"picker_show_details":false}})";
  const FilesSettings bothOff{.details = false, .pickerDetails = false};
  expect(adopted(root, kBrowser, kPicker, false) == bothOff, "Files takes the picker service's choice along");
  expect(adopted(root, kPicker, kBrowser, true) == bothOff, "the picker service takes Files' choice along");
  expect(adopted(root, R"({"files":{"picker_show_details":true}})", kPicker, false) == FilesSettings{.pickerDetails = false},
         "the picker service's choice wins over that of Files' own pick dialogs");

  std::error_code ec;
  fs::remove_all(root, ec);
  return g_failures == 0 ? 0 : 1;
}
