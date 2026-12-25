// Rows that depend on a switch: they show while it is on, and the switch itself never hides. The dock's display
// picker shows when displays can differ.

#include "config/config_types.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "shell/settings/settings_bar_management.h"
#include "shell/settings/settings_registry.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <cstdlib>
#include <linux/input-event-codes.h>
#include <memory>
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
    config.calendar.enabled = true;
    config.calendar.dedupeEvents = false;
    expect(shows(config, merge), "Merge Duplicate Events stays when it is off");
    config.calendar.enabled = false;
    expect(!shows(config, merge), "Merge Duplicate Events hides without calendars");
  }

  void testSchedules() {
    Config config;
    config.location.customSchedule = false;
    config.brightness.scheduled = false;
    for (const Path& path :
         {Path{"location", "sunset"}, Path{"location", "sunrise"}, Path{"brightness", "scheduled_day"},
          Path{"brightness", "scheduled_night"}}) {
      expect(!shows(config, path), path.back() + " hides while its switch is off");
    }
    expect(
        shows(config, {"location", "custom_schedule"}) && shows(config, {"brightness", "scheduled"}),
        "the switches stay"
    );
    config.location.customSchedule = true;
    config.brightness.scheduled = true;
    for (const Path& path :
         {Path{"location", "sunset"}, Path{"location", "sunrise"}, Path{"brightness", "scheduled_day"},
          Path{"brightness", "scheduled_night"}}) {
      expect(shows(config, path), path.back() + " shows while its switch is on");
    }
  }

  void testScheduleFillsTimes() {
    Config config;
    config.location.sunset = "20:15";
    config.location.sunrise.clear();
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

  Button* buttonNamed(Node& root, std::string_view text) {
    if (auto* button = dynamic_cast<Button*>(&root);
        button != nullptr && button->label() != nullptr && button->label()->text() == text) {
      return button;
    }
    for (const auto& child : root.children()) {
      if (auto* found = buttonNamed(*child, text); found != nullptr) {
        return found;
      }
    }
    return nullptr;
  }

  void click(Button& button) {
    button.inputArea()->setSize(80.0F, 32.0F); // no renderer here lays the row out
    button.inputArea()->dispatchPress(1.0F, 1.0F, BTN_LEFT, true);
    button.inputArea()->dispatchPress(1.0F, 1.0F, BTN_LEFT, false);
  }

  void testDockPicker() {
    Config config;
    std::string renaming[4];
    std::string selected = "none";
    bool created = false;
    const auto page = [&](bool severalDisplays) {
      auto content = std::make_unique<Flex>();
      settings::addSettingsBarManagement(
          *content,
          settings::SettingsBarManagementContext{
              .config = config,
              .selectedSection = "desktop-dock",
              .renamingBarName = renaming[0],
              .renamingMonitorOverrideBarName = renaming[1],
              .renamingMonitorOverrideMatch = renaming[2],
              .renamingDockMonitorOverride = renaming[3],
              .severalDisplays = severalDisplays,
              .selectMonitorOverride = [&](std::string key) { selected = std::move(key); },
              .createDockMonitorOverride = [&] { created = true; },
          }
      );
      return content;
    };
    expect(page(false)->children().empty(), "one display needs no picker");

    const auto several = page(true);
    auto* add = buttonNamed(*several, "Customize for a display");
    expect(add != nullptr, "several displays can get their own dock");
    if (add != nullptr) {
      click(*add);
      expect(created, "the button opens the dialog");
    }

    config.dock.monitorOverrides.push_back({.tableName = "laptop", .match = "eDP-1"});
    const auto kept = page(false);
    auto* laptop = buttonNamed(*kept, "eDP-1");
    expect(laptop != nullptr, "a display with its own dock stays reachable");
    if (laptop != nullptr) {
      click(*laptop);
      expect(selected == "laptop", "picking it selects its settings");
    }
  }

} // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    return 1;
  }
  setenv("ANDROMEDA_ASSETS_DIR", argv[1], 1);
  i18n::Service::instance().init("en");
  testCalendar();
  testSchedules();
  testScheduleFillsTimes();
  testDockPicker();
  return g_failures == 0 ? 0 : 1;
}
