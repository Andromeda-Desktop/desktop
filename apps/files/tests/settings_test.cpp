#include "files_settings.h"

#include "core/input/key_modifiers.h"
#include "tests/test_main.h"

#include <cstdio>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++g_failures;
    }
  }

  FilesSettings good(std::string_view text, const char* what) {
    const auto result = files_settings::parse(text);
    if (const auto* error = std::get_if<SettingsFileError>(&result)) {
      std::fprintf(stderr, "FAIL: %s: %s (line %d)\n", what, error->message.c_str(), error->line);
      ++g_failures;
      return {};
    }
    return std::get<FilesSettings>(result);
  }

  int errorLine(std::string_view text) {
    const auto result = files_settings::parse(text);
    const auto* error = std::get_if<SettingsFileError>(&result);
    return error == nullptr ? -1 : error->line;
  }

  bool contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }
} // namespace

TEST_MAIN(settings) {
  expect(good("", "an empty file") == FilesSettings{}, "an empty file gives the defaults");

  FilesSettings all;
  all.singleClick = true;
  all.start = FilesSettings::Start::Folder;
  all.startFolder = "/home/me/Work";
  all.restoreTabs = false;
  all.tabBar = FilesSettings::TabBar::Two;
  all.newTab = FilesSettings::NewTab::End;
  all.fullPath = true;
  all.foldersFirst = false;
  all.folderSizes = false;
  all.gitMarks = true;
  all.details = false;
  all.pickerDetails = false;
  all.typing = FilesSettings::Typing::Search;
  all.askTrash = true;
  all.askDelete = false;
  all.hidden = {"network", "tags"};
  all.keys = {{"view.split", KeyChord{XKB_KEY_t, KeyMod::Ctrl | KeyMod::Alt}}, {"view.terminal", std::nullopt}, {"edit.trash", KeyChord{XKB_KEY_F8, 0}}};
  const std::string written = files_settings::write(all, "");
  expect(good(written, "a written file") == all, "every setting survives a write and a read");
  expect(files_settings::write(all, written) == written, "a second write changes nothing");

  const std::string kept = files_settings::write(FilesSettings{}, "[view]\nfuture = 3\n[later]\nx = 1\n[keys]\n\"view.split\" = \"f7\"\n");
  expect(contains(kept, "future = 3") && contains(kept, "[later]"), "keys this version does not know stay");
  expect(!contains(kept, "keys"), "no changed shortcut, no [keys] table");

  expect(errorLine("[open]\nclick = \"triple\"\n") == 2, "an unknown word is an error with its line");
  expect(errorLine("[ask]\ntrash = 1\n") == 2, "a wrong type is an error with its line");
  expect(errorLine("[open]\nstart_folder = \"Work\"\n") == 2, "a start folder is a full path");
  expect(errorLine("[sidebar]\nhidden = \"network\"\n") == 2, "hidden rows are a list");
  expect(errorLine("[keys]\n\"view.split\" = \"ctrl+nothing\"\n") == 2, "a bad key is an error with its line");
  expect(errorLine("open = 1\n") == 1, "a table must be a table");
  expect(errorLine("[open\n") == 1, "broken TOML is an error with its line");
  expect(good("[keys]\n\"view.split\" = \"\"\n", "an empty key").keys.at("view.split") == std::nullopt, "an empty key removes the shortcut");
  return g_failures == 0 ? 0 : 1;
}
