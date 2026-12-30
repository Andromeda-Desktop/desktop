// Rows that depend on a switch: they show while it is on, and the switch itself never hides. The choice of
// a display's own dock shows when displays can differ.

#include "calendar/calendar_settings.h"
#include "config/config_types.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_content_dock.h"
#include "shell/settings/settings_places.h"
#include "shell/settings/settings_registry.h"
#include "system/brightness_settings.h"
#include "system/location_settings.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdlib>
#include <print>
#include <string>
#include <string_view>
#include <vector>

namespace {

  int g_failures = 0;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "settings_reachable_rows: FAIL: {}", message);
      ++g_failures;
    }
  }

  using Path = std::vector<std::string>;

  const settings::SettingEntry* rowAt(const std::vector<settings::SettingEntry>& registry, const Path& path) {
    const auto it = std::ranges::find(registry, path, &settings::SettingEntry::path);
    return it != registry.end() ? &*it : nullptr;
  }

  bool shows(const Config& config, const Path& path) {
    settings::RegistryEnvironment env;
    env.gammaControlAvailable = true;
    const auto registry = settings::buildSettingsRegistry(config, nullptr, nullptr, env);
    const auto* row = rowAt(registry, path);
    return row != nullptr && (!row->visibleWhen || row->visibleWhen(config));
  }

  void testCalendar() {
    const Path merge{"calendar", "dedupe_events"};
    Config config;
    CalendarConfig& calendar = config.features.get<CalendarConfig>();
    calendar.enabled = true;
    calendar.dedupeEvents = false;
    expect(shows(config, merge), "Merge Duplicate Events stays when it is off");
    calendar.enabled = false;
    expect(!shows(config, merge), "Merge Duplicate Events hides without calendars");
  }

  void testSchedules() {
    Config config;
    config.features.get<LocationConfig>().customSchedule = false;
    config.features.get<BrightnessConfig>().scheduled = false;
    for (const Path& path :
         {Path{"location", "sunset"}, Path{"location", "sunrise"}, Path{"brightness", "scheduled_day"},
          Path{"brightness", "scheduled_night"}}) {
      expect(!shows(config, path), path.back() + " hides while its switch is off");
    }
    expect(
        shows(config, {"location", "custom_schedule"}) && shows(config, {"brightness", "scheduled"}),
        "the switches stay"
    );
    config.features.get<LocationConfig>().customSchedule = true;
    config.features.get<BrightnessConfig>().scheduled = true;
    for (const Path& path :
         {Path{"location", "sunset"}, Path{"location", "sunrise"}, Path{"brightness", "scheduled_day"},
          Path{"brightness", "scheduled_night"}}) {
      expect(shows(config, path), path.back() + " shows while its switch is on");
    }
  }

  void testScheduleFillsTimes() {
    Config config;
    config.features.get<LocationConfig>().sunset = "20:15";
    config.features.get<LocationConfig>().sunrise.clear();
    const auto registry = settings::buildSettingsRegistry(config, nullptr);
    const auto* row = rowAt(registry, {"location", "custom_schedule"});
    const auto* toggle = row != nullptr ? std::get_if<settings::ToggleSetting>(&row->control) : nullptr;
    if (toggle == nullptr || !toggle->groupedCommit) {
      expect(false, "the custom schedule switch commits its times");
      return;
    }
    const auto on = toggle->groupedCommit(true);
    expect(
        on.size() == 2
            && on[0].first == Path{"location", "custom_schedule"}
            && on[0].second == ConfigOverrideValue{true},
        "turning it on writes the switch"
    );
    expect(on.size() == 2 && on[1].first == Path{"location", "sunrise"}, "only the missing time is filled in");
    expect(toggle->groupedCommit(false).size() == 1, "turning it off writes nothing else");
  }

  void testDockScreens() {
    DockSettings dock;
    expect(settings::dockScreens(dock, 1).empty(), "one display needs no choice of dock");
    expect(settings::dockScreens(dock, 2).size() == 1, "several displays can get their own dock");
    dock.monitorOverrides.push_back({.tableName = "laptop", .match = "eDP-1"});
    const auto kept = settings::dockScreens(dock, 1);
    expect(
        kept.size() == 2 && kept[0].table.empty() && kept[1].table == "laptop" && kept[1].label == "eDP-1",
        "a display with its own dock stays reachable"
    );
  }

  void testUpdateChannel() {
    const auto* place = settings::settingsPlaceFromId("place:update-options/settings.update.channel");
    expect(place != nullptr && settings::settingsPlaceTitle(*place) == "Update channel", "Update channel has a reachable row");
    for (const char* query : {"stable", "early", "own source"}) {
      expect(std::ranges::any_of(settings::matchPlaces(query), [place](const settings::PlaceHit& hit) {
        return hit.place == place;
      }), std::string(query) + " finds the update channel row");
    }
  }

} // namespace

TEST_MAIN(settings_reachable_rows) {
  if (argc != 2) {
    return 1;
  }
  setenv("ANDROMEDA_ASSETS_DIR", argv[1], 1);
  i18n::Service::instance().init("en");
  testCalendar();
  testSchedules();
  testScheduleFillsTimes();
  testDockScreens();
  testUpdateChannel();
  return g_failures == 0 ? 0 : 1;
}
