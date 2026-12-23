#include "files_settings.h"

#include "core/files/directory_watcher.h"
#include "protocols/settings_defaults_check.h"
#include "protocols/settings_scopes_check.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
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
    FilesSettingsFile file("files", dirs, parseFilesSettings, writeFilesSettings);
    adoptFilesState(file, state, root / "other.json", picker);
    return file.settings();
  }
} // namespace

int main(int argc, char** argv) {
  const std::string scopes = settings_scopes::problems(argc > 1 ? argv[1] : "", "files", writeFilesSettings({}, ""));
  expect(scopes.empty(), scopes.c_str());
  const std::string installed =
      settings_defaults::problems(argc > 2 ? argv[2] : "", writeFilesSettings({}, ""), parseFilesSettings);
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

  const std::string written = writeFilesSettings(bothOff, "[view]\nother = 1\n");
  expect(written.find("other = 1") != std::string::npos, "a key Files does not know is kept");
  const auto back = parseFilesSettings(written);
  expect(std::holds_alternative<FilesSettings>(back) && std::get<FilesSettings>(back) == bothOff, "a write reads back");
  const auto partial = parseFilesSettings("[view]\ndetails = 'no'\npicker_details = false\n");
  expect(std::holds_alternative<FilesSettings>(partial)
             && std::get<FilesSettings>(partial) == FilesSettings{.pickerDetails = false},
         "a bad value loses only its own key");
  expect(std::holds_alternative<SettingsFileError>(parseFilesSettings("[view\n")), "a syntax error is reported");

  std::error_code ec;
  fs::remove_all(root, ec);
  return g_failures == 0 ? 0 : 1;
}
