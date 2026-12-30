#include "i18n/i18n.h"
#include "shell/settings/settings_provider.h"
#include "shell/settings/quick_setting.h"
#include "shell/settings/settings_pages.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdlib>

namespace {

  using namespace settings;

  SettingEntry entryOf(const std::vector<SettingEntry>& registry, std::string_view key) {
    const auto it = std::ranges::find(registry, key, settingEntryKey);
    TEST_CHECK(it != registry.end());
    return *it;
  }

  // The one value a change writes to the entry's own path.
  template <typename T> bool writes(const SettingWrite& write, const SettingEntry& entry, const T& value) {
    return write.clears.empty() && write.values.size() == 1 && write.values.front().first == entry.path
        && write.values.front().second == ConfigOverrideValue{value};
  }

} // namespace

TEST_MAIN(launcher_settings) {
  TEST_CHECK(argc == 2);
  setenv("ANDROMEDA_ASSETS_DIR", argv[1], 1);
  i18n::Service::instance().init("en");
  const Config config{};
  const auto registry = settings::buildSettingsRegistry(config, nullptr);
  const auto wifi = launcher::settingsResults(registry, config, "wifi");
  TEST_CHECK(std::ranges::contains(wifi, "wifi", &LauncherResult::id));
  const auto dark = launcher::settingsResults(registry, config, "dark");
  TEST_CHECK(std::ranges::contains(dark, "entry:theme.mode", &LauncherResult::id));
  const auto display = launcher::settingsResults(registry, config, "display");
  const auto displays = std::ranges::find(display, "displays", &LauncherResult::id);
  TEST_CHECK(displays != display.end() && displays->score > 0.0);
  for (const auto* word : {"sticky", "slow", "bounce", "mouse keys", "dwell", "hover", "click", "assistive"}) {
    const auto found = launcher::settingsResults(registry, config, word);
    TEST_CHECK(std::ranges::contains(found, "accessibility", &LauncherResult::id));
  }

  // A row a page draws by hand has no registry entry; the launcher lists it and opens it in the window.
  const auto resolution = launcher::settingsResults(registry, config, "resolution");
  const auto drawn = std::ranges::max_element(resolution, {}, &LauncherResult::score);
  TEST_CHECK(drawn != resolution.end() && drawn->id == "place:displays/settings.displays.resolution");
  TEST_CHECK(!drawn->control.has_value());

  // Each kind writes what the Settings window writes.
  const auto magnification = entryOf(registry, "dock.magnification");
  TEST_CHECK(quickSetting(magnification)->kind == QuickSetting::Kind::Switch);
  TEST_CHECK(writes(quickSettingWrite(magnification, 1.0), magnification, true));
  TEST_CHECK(writes(quickSettingWrite(magnification, 0.0), magnification, false));

  auto icon = entryOf(registry, "theme-overrides.dock.icon");
  const auto level = quickSetting(icon);
  TEST_CHECK(level->kind == QuickSetting::Kind::Level && level->text == "48");
  TEST_CHECK(writes(quickSettingWrite(icon, 50.2), icon, std::int64_t{50}));
  TEST_CHECK(writes(quickSettingWrite(icon, 1e6), icon, static_cast<std::int64_t>(level->maxValue)));
  TEST_CHECK(writes(quickSettingWrite(icon, -1e6), icon, static_cast<std::int64_t>(level->minValue)));
  showQuickSetting(icon, 52.0);
  TEST_CHECK(quickSetting(icon)->text == "52");

  auto position = entryOf(registry, "dock.position");
  TEST_CHECK(quickSetting(position)->kind == QuickSetting::Kind::Choice);
  // An edge is the dock's own, so the choice also takes it out of the panel.
  const auto left = quickSettingWrite(position, "left");
  TEST_CHECK(left.clears.empty() && left.values.size() == 2);
  TEST_CHECK(std::ranges::contains(left.values, std::pair(position.path, ConfigOverrideValue{std::string("left")})));
  TEST_CHECK(std::ranges::contains(
      left.values, std::pair(std::vector<std::string>{"dock", "place"}, ConfigOverrideValue{std::string("edge")})
  ));
  TEST_CHECK(quickSettingWrite(position, "nowhere").values.empty());
  showQuickSetting(position, "left");
  TEST_CHECK(quickSetting(position)->text == "Left");
  TEST_CHECK((quickSettingReset(position).clears == std::vector<std::vector<std::string>>{position.path, {"dock", "place"}}));

  // Security never changes from search, whatever its control; neither does text.
  for (const SettingEntry& entry : registry) {
    const std::string_view page = settingsPageForEntry(entry).id;
    TEST_CHECK((page != "privacy" && page != "lock-screen") || !quickSetting(entry).has_value());
    TEST_CHECK(!std::holds_alternative<TextSetting>(entry.control) || !quickSetting(entry).has_value());
  }

  // Rows carry their control only where a change can land, and one that rebuilds the launcher closes it.
  const auto dock = launcher::settingsResults(registry, config, "magnification", true);
  const auto row = std::ranges::find(dock, "entry:dock.magnification", &LauncherResult::id);
  TEST_CHECK(row != dock.end() && row->control.has_value() && !row->control->closes);
  const auto plain = launcher::settingsResults(registry, config, "magnification");
  TEST_CHECK(std::ranges::none_of(plain, [](const auto& r) { return r.control.has_value(); }));
  // tests/e2e/launcher_settings.sh and launcher_reopen.sh press Enter on the first row of these.
  for (const auto& [query, key] : {
           std::pair{"magnification", "entry:dock.magnification"},
           std::pair{"dock magnification", "entry:dock.magnification"},
           std::pair{"magnified size", "entry:dock.magnification_scale"},
           std::pair{"dock position", "entry:dock.position"},
           std::pair{"lock before suspend", "entry:lockscreen.lock_before_suspend"},
       }) {
    const auto rows = launcher::settingsResults(registry, config, query, true);
    TEST_CHECK(!rows.empty() && std::ranges::max_element(rows, {}, &LauncherResult::score)->id == key);
  }
  TEST_CHECK(launcher::settingControl(entryOf(registry, "shell.launcher.layout"))->closes);
  TEST_CHECK(!launcher::settingControl(entryOf(registry, "accessibility.ui_scale")).has_value());
  TEST_CHECK(!launcher::settingControl(entryOf(registry, "shell.launcher.track_usage"))->closes);
  return 0;
}
