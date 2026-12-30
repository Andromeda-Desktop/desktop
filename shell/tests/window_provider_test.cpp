#include "launcher/window_provider.h"

#include "compositors/workspace_backend.h"
#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <string>
#include <vector>

namespace {
  std::vector<std::string> ids(const std::vector<LauncherResult>& results) {
    std::vector<std::string> out;
    std::ranges::transform(results, std::back_inserter(out), &LauncherResult::id);
    return out;
  }
  using Ids = std::vector<std::string>;
} // namespace

TEST_MAIN(window_provider) {
  i18n::Service::instance().init("en");
  const std::vector<launcher::WindowRow> rows{
      {.id = "release", .title = "Release notes", .app = "Editor", .appId = "dev.andromeda.Editor", .workspace = "Workspace 2"},
      {.id = "meeting", .title = "Meeting notes", .app = "Vivaldi", .appId = "vivaldi-stable", .workspace = "Work"},
      {.id = "pull", .title = "Pull request 12", .app = "Vivaldi", .appId = "vivaldi-stable", .workspace = "Work", .minimized = true},
      {.id = "app", .title = "Files", .app = "Files", .appId = "dev.andromeda.Files", .workspace = {}},
      {.id = "untitled", .title = {}, .app = "Xeyes", .appId = "xeyes", .workspace = {}},
  };

  // No text: every window, by title.
  const auto all = launcher::windowResults(rows, " ");
  TEST_CHECK(ids(all) == (Ids{"app", "meeting", "pull", "release", "untitled"}));
  // The row says where the window is, and never the same words twice.
  TEST_CHECK(all[1].subtitle == "Vivaldi · Work");
  TEST_CHECK(all[2].subtitle == "Vivaldi · Work · " + i18n::tr("common.minimized"));
  TEST_CHECK(all[0].subtitle.empty());
  TEST_CHECK(all[4].title == "Xeyes" && all[4].subtitle.empty());

  // The title first; its start beats a later word, and a word of the app narrows it.
  TEST_CHECK(ids(launcher::windowResults(rows, "notes")) == (Ids{"meeting", "release"}));
  TEST_CHECK(ids(launcher::windowResults(rows, "RELEASE")) == Ids{"release"});
  TEST_CHECK(ids(launcher::windowResults(rows, "notes vivaldi")) == Ids{"meeting"});
  // Only the app matches: its windows, under every title match.
  const auto vivaldi = launcher::windowResults(rows, "vivaldi");
  TEST_CHECK(ids(vivaldi) == (Ids{"meeting", "pull"}));
  TEST_CHECK(vivaldi.front().score < launcher::windowResults(rows, "request").front().score);
  // The app row "Settings" brings the open Settings window up, so the main search does not list the window beside it.
  // Its own search does, and so does any other app's window.
  const std::vector<launcher::WindowRow> own{
      {.id = "settings", .title = "Settings", .app = "Settings", .appId = "dev.andromeda.Settings", .workspace = "Work"},
      {.id = "other", .title = "Settings", .app = "Vivaldi", .appId = "vivaldi-stable", .workspace = "Work"},
  };
  TEST_CHECK(ids(launcher::windowResults(own, "settings", true)) == Ids{"other"});
  TEST_CHECK(launcher::windowResults(own, "settings").size() == 2);
  // Letters scattered over a title are not a match.
  TEST_CHECK(launcher::windowResults(rows, "rlse").empty());

  TEST_CHECK(launcher::workspaceTitle({.output = "DP-1", .name = {}, .position = 2}, false) == "Workspace 2");
  TEST_CHECK(launcher::workspaceTitle({.output = "DP-1", .name = "Mail", .position = 2}, true) == "Mail · DP-1");

  // A provider with no compositor answers nothing and acts on nothing.
  WindowProvider provider(nullptr);
  TEST_CHECK(provider.includeInGlobalSearch() && provider.query("notes").empty());
  TEST_CHECK(provider.runAction({.id = "release"}, "workspace:1/DP-1") == LauncherActionOutcome::Ignored);
  return 0;
}
