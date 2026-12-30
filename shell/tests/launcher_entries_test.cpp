// Which progress an app's icon shows, from what apps report and from the jobs the shell knows.
#include "models/launcher_entries.h"
#include "shell/live_activity.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <limits>
#include <string>

TEST_MAIN(launcher_entries) {
  using Shown = std::map<std::string, float>;
  constexpr auto kChrome = "application://Google-Chrome.desktop";
  TEST_CHECK(LauncherEntries::appId(kChrome) == "google-chrome");
  for (const char* bad : {"", "google-chrome", "application://", "application://.desktop", "file:///a.desktop"}) {
    TEST_CHECK(LauncherEntries::appId(bad).empty());
  }

  LauncherEntries entries;
  // A value alone shows nothing until the app says it is visible.
  TEST_CHECK(!entries.apply(":1.5", kChrome, {.progress = 0.25}));
  TEST_CHECK(entries.apply(":1.5", kChrome, {.visible = true}));
  TEST_CHECK(entries.progress() == Shown({{"google-chrome", 0.25F}}));
  // Less than a percent: nothing to draw.
  TEST_CHECK(!entries.apply(":1.5", kChrome, {.progress = 0.2512}));
  TEST_CHECK(entries.apply(":1.5", kChrome, {.progress = 7.0}));
  TEST_CHECK(entries.progress().at("google-chrome") == 1.0F);
  TEST_CHECK(!entries.apply(":1.5", kChrome, {.progress = std::numeric_limits<double>::quiet_NaN()}));
  TEST_CHECK(!entries.apply(":1.6", "nonsense", {.progress = 0.5, .visible = true}));
  // The app quits without a last word.
  TEST_CHECK(entries.drop(":1.5") && entries.progress().empty() && !entries.drop(":1.5"));

  // One sender cannot fill the list.
  for (int i = 0; i < 100; ++i) {
    (void)entries.apply(":1.7", "application://a" + std::to_string(i) + ".desktop", {.progress = 0.5, .visible = true});
  }
  TEST_CHECK(entries.progress().size() == 8U);

  LiveActivities live;
  live.setAppProgress({{"google-chrome", 0.5F}, {"dev.andromeda.files", 0.9F}});
  TEST_CHECK(live.progressOf("Google-Chrome") == 0.5F && !live.progressOf("firefox").has_value());
  TEST_CHECK(!live.progressOf("").has_value());
  // The shell's own jobs come before what the app says; two of them show their mean.
  live.set({{.key = "a", .progress = 0.25F, .appId = "dev.andromeda.Files"},
            {.key = "b", .progress = 0.75F, .appId = "dev.andromeda.Files"},
            {.key = "c", .progress = 0.1F},
            {.key = "d", .appId = "dev.andromeda.Files"}});
  TEST_CHECK(live.progressOf("dev.andromeda.Files") == 0.5F);

  // The rank decides the order, not which feature came first; nobody's own text shows while someone else watches.
  live.add(LiveRank::Transfer, [](std::vector<LiveActivity>& items, bool) {
    items.push_back({.key = "one"});
    items.push_back({.key = "two"});
  });
  live.addOne(LiveRank::Speech, "speech", true, [] {
    return std::optional(LiveActivity{.key = "", .subtitle = "Dear Asha", .ownText = true});
  });
  live.addOne(LiveRank::CopiedText, "text", false, [] { return std::optional<LiveActivity>(); });
  live.add(LiveRank::Call, [](std::vector<LiveActivity>& items, bool) { items.push_back({.key = "call"}); });
  std::string order;
  for (const LiveActivity& item : live.gather()) {
    order += item.key + (item.card ? "* " : " ");
  }
  TEST_CHECK(order == "call speech* one two ");
  TEST_CHECK(live.gather()[1].subtitle == "Dear Asha");
  live.setWatched(true);
  TEST_CHECK(live.gather()[1].subtitle.empty());
  return 0;
}
