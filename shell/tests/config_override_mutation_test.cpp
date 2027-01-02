// Locks the atomic set-and-clear contract of ConfigService::mutateOverrides. Switching a calendar
// account to another provider writes the new keys and retires the ones the new provider does not own.
// Doing that as a clear followed by a set publishes an intermediate account that is neither shape and
// fails schema validation, so the mutation must reach the config exactly once.

#include "bar/bar_overrides.h"
#include "bar/bar_widget_config.h"
#include "calendar/calendar_settings.h"
#include "capture/screenshot_settings.h"
#include "bar/panel_anchor_settings.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "dock/dock_settings.h"
#include "idle/idle_settings.h"
#include "notification/notification_settings.h"
#include "protocols/async_file_writer.h"
#include "scripting/plugin_registry.h"
#include "tests/async_file_wait.h"
#include "widgets/placed_widgets.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <print>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

  int g_failures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "config_override_mutation: FAIL: {}", message);
      ++g_failures;
    }
  }

  void writeFile(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    out << content;
  }

  const CalendarConfig::Account* findAccount(const Config& config, std::string_view id) {
    const auto& accounts = calendarSettings(config).accounts;
    const auto it = std::ranges::find(accounts, id, &CalendarConfig::Account::id);
    return it == accounts.end() ? nullptr : &*it;
  }

  const DockMonitorOverride* findDockMonitorOverride(const Config& config, std::string_view tableName) {
    const DockSettings& dock = dockSettings(config);
    const auto it = std::ranges::find(dock.monitorOverrides, tableName, &DockMonitorOverride::tableName);
    return it == dock.monitorOverrides.end() ? nullptr : &*it;
  }

} // namespace

TEST_MAIN(config_override_mutation) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("noctalia-override-mutation-" + std::to_string(::getpid()));
  removeTree(root);
  writeFile(root / "config" / "andromeda" / "shell" / "config.toml", "[dock]\nenabled = true\n");

  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);

  const std::vector<std::string> typePath{"calendar", "account", "feed", "type"};
  const std::vector<std::string> serverUrlPath{"calendar", "account", "feed", "server_url"};
  const std::vector<std::string> vdirPath{"calendar", "account", "feed", "path"};

  {
    ConfigService config;

    std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> create;
    create.emplace_back(std::vector<std::string>{"calendar", "enabled"}, true);
    create.emplace_back(typePath, std::string("ics"));
    create.emplace_back(serverUrlPath, std::string("https://example.com/calendar.ics"));
    expect(config.setOverrides(std::move(create)), "ics account writes");
    expect(config.hasOverride(serverUrlPath), "server_url stored for the ics account");

    int reloads = 0;
    config.addReloadCallback(kEverySetting, [&reloads]() { ++reloads; }, "mutation-test");

    // Switch the account to a local vdir directory. `server_url` is a hard error on a vdir account and
    // `path` is required, so both edits belong to the same commit.
    std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> switchToVdir;
    switchToVdir.emplace_back(typePath, std::string("vdir"));
    switchToVdir.emplace_back(vdirPath, std::string("/tmp/noctalia-vdir-mutation-test"));
    expect(config.mutateOverrides(switchToVdir, {serverUrlPath}, nullptr), "provider switch writes");

    expect(reloads == 1, "provider switch reaches the config exactly once");
    expect(!config.hasOverride(serverUrlPath), "server_url retired by the switch");
    expect(config.hasOverride(vdirPath), "path stored by the switch");
    expect(config.lastMutationError().empty(), "provider switch produced no mutation error");

    const CalendarConfig::Account* account = findAccount(config.config(), "feed");
    expect(account != nullptr, "account survives the switch");
    if (account != nullptr) {
      expect(account->type == "vdir", "account type is vdir");
      expect(account->path == "/tmp/noctalia-vdir-mutation-test", "account path is set");
      expect(account->serverUrl.empty(), "account server_url is cleared");
    }

    // A mutation that changes nothing must not commit, so consumers are not woken for a no-op.
    expect(config.mutateOverrides({}, {serverUrlPath}, nullptr), "clearing an absent key succeeds");
    expect(reloads == 1, "no-op mutation does not reach the config");

    expect(createDockMonitorOverride(config, "eDP-1"), "dock monitor override is created");
    expect(isOverrideOnlyDockMonitorOverride(config, "eDP-1"), "created dock monitor override is GUI-owned");
    const DockMonitorOverride* dockOverride = findDockMonitorOverride(config.config(), "eDP-1");
    expect(dockOverride != nullptr, "created dock monitor override is loaded");
    if (dockOverride != nullptr) {
      expect(dockOverride->match == "eDP-1", "created dock monitor override defaults match to its table name");
    }

    const std::vector<std::string> dockIconSizePath{"dock", "monitor", "eDP-1", "icon_size"};
    expect(config.setOverride(dockIconSizePath, std::int64_t{42}), "dock monitor setting is written");
    expect(renameDockMonitorOverride(config, "eDP-1", "laptop"), "dock monitor override is renamed");
    expect(!config.hasOverride(dockIconSizePath), "renamed dock monitor override removes the old table");
    expect(
        config.hasOverride({"dock", "monitor", "laptop", "icon_size"}),
        "renamed dock monitor override retains its settings"
    );
    dockOverride = findDockMonitorOverride(config.config(), "laptop");
    expect(
        dockOverride != nullptr && dockOverride->match == "laptop", "renamed dock monitor override updates its match"
    );

    expect(deleteDockMonitorOverride(config, "laptop"), "dock monitor override is deleted");
    expect(findDockMonitorOverride(config.config(), "laptop") == nullptr, "deleted dock monitor override is unloaded");
  }

  // A display's table that the user's file holds keeps its name and stays, also with Settings values on it.
  const std::filesystem::path fileDisplayRoot = root / "file-display-case";
  writeFile(
      fileDisplayRoot / "config" / "andromeda" / "shell" / "config.toml", "[dock.monitor.desk]\nmatch = \"DP-1\"\n"
  );
  ::setenv("ANDROMEDA_CONFIG_HOME", (fileDisplayRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (fileDisplayRoot / "state").c_str(), 1);
  {
    ConfigService config;
    expect(
        config.setOverride({"dock", "monitor", "desk", "icon_size"}, std::int64_t{42}),
        "a setting of a display from the config file is written"
    );
    expect(!isOverrideOnlyDockMonitorOverride(config, "desk"), "the config file's display table is not GUI-owned");
    expect(!renameDockMonitorOverride(config, "desk", "office"), "the config file's display table is not renamed");
    expect(!deleteDockMonitorOverride(config, "desk"), "the config file's display table is not deleted");
    const DockMonitorOverride* desk = findDockMonitorOverride(config.config(), "desk");
    expect(
        desk != nullptr && desk->match == "DP-1" && desk->iconSize == 42,
        "a refused rename and delete leave the display table as it was"
    );

    expect(!createDockMonitorOverride(config, "DP-1"), "a display with a table gets no second one");
    expect(createDockMonitorOverride(config, "HDMI-A-1"), "a second display gets a table");
    expect(!renameDockMonitorOverride(config, "HDMI-A-1", "DP-1"), "no rename onto another table's display");
    expect(renameDockMonitorOverride(config, "HDMI-A-1", "tv"), "a table from the overrides is renamed");
    expect(deleteDockMonitorOverride(config, "tv"), "a table from the overrides is deleted");
    expect(findDockMonitorOverride(config.config(), "tv") == nullptr, "the deleted display table is unloaded");
  }

  const std::filesystem::path overlayRoot = root / "overlay-case";
  writeFile(overlayRoot / "config" / "andromeda" / "shell" / "config.toml", "[dock]\nenabled = true\n");
  writeFile(
      overlayRoot / "state" / "andromeda" / "shell" / "settings.toml", "config_version = 14\n"
  );
  ::setenv("ANDROMEDA_CONFIG_HOME", (overlayRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (overlayRoot / "state").c_str(), 1);
  {
    ConfigService config;
    const auto stateDir = overlayRoot / "state" / "andromeda" / "shell";
    expect(std::filesystem::exists(stateDir / "overrides.toml"), "legacy settings.toml was renamed to overrides.toml");
    expect(!std::filesystem::exists(stateDir / "settings.toml"), "legacy settings.toml is gone after the rename");
  }

  // A bar-inherited widget setting resolves an unset value from the bar, so an explicit value equal to the
  // widget schema default is a real override and must survive the no-op override pruning.
  const std::filesystem::path inheritRoot = root / "bar-inherit-case";
  writeFile(
      inheritRoot / "config" / "andromeda" / "shell" / "config.toml",
      "[bar.default]\nshow_tooltip = false\n\n[widget.clock]\ntype = \"clock\"\n"
  );
  ::setenv("ANDROMEDA_CONFIG_HOME", (inheritRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (inheritRoot / "state").c_str(), 1);
  {
    ConfigService config;
    const std::vector<std::string> tooltipPath{"widget", "clock", "show_tooltip"};
    expect(config.setOverride(tooltipPath, true), "explicit widget show_tooltip = true was accepted");
    expect(config.hasOverride(tooltipPath), "explicit widget show_tooltip = true survived pruning");
    expect(config.clearOverride(tooltipPath), "widget show_tooltip override was cleared");
    expect(!config.hasOverride(tooltipPath), "clearing restored inheritance from the bar");
  }

  // shell.panel_anchor_bar names a bar: renaming that bar in Settings must carry the key along, or every
  // panel open without a source bar (IPC, shortcuts) fails on the stale name. Deleting it clears the key.
  const std::filesystem::path anchorRoot = root / "anchor-bar-case";
  writeFile(anchorRoot / "config" / "andromeda" / "shell" / "config.toml", "");
  ::setenv("ANDROMEDA_CONFIG_HOME", (anchorRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (anchorRoot / "state").c_str(), 1);
  {
    ConfigService config;
    expect(createBarOverride(config, "second"), "second bar was created");
    expect(config.setOverride({"shell", "panel_anchor_bar"}, std::string("default")), "anchor bar was set");
    int reloads = 0;
    std::string anchorAtReload;
    config.addReloadCallback(
        kEverySetting,
        [&] {
          ++reloads;
          anchorAtReload = panelAnchorBar(config.config());
        },
        "anchor-test"
    );
    expect(renameBarOverride(config, "default", "topbar"), "anchor bar was renamed");
    expect(reloads == 1 && anchorAtReload == "topbar", "the rename and its anchor bar arrive in one reload");
    expect(panelAnchorBar(config.config()) == "topbar", "rename carried panel_anchor_bar to the new name");
    expect(renameBarOverride(config, "second", "other"), "non-anchor bar was renamed");
    expect(panelAnchorBar(config.config()) == "topbar", "renaming another bar left panel_anchor_bar alone");
    expect(deleteBarOverride(config, "topbar"), "anchor bar was deleted");
    expect(panelAnchorBar(config.config()).empty(), "deleting the anchor bar cleared panel_anchor_bar");
  }

  // A file's monitor table counts by its `match`, also when its key is another word.
  const std::filesystem::path matchRoot = root / "bar-match-case";
  writeFile(
      matchRoot / "config" / "andromeda" / "shell" / "config.toml",
      "[bar.main.monitor.side]\nmatch = \"DP-1\"\n"
  );
  ::setenv("ANDROMEDA_CONFIG_HOME", (matchRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (matchRoot / "state").c_str(), 1);
  {
    ConfigService config;
    expect(
        config.setOverride({"bar", "main", "monitor", "DP-1", "thickness"}, std::int64_t{57}),
        "a setting of a bar's display from the config file is written"
    );
    expect(!isOverrideOnlyBar(config, "main"), "the config file's bar is not GUI-owned");
    expect(!isOverrideOnlyMonitorOverride(config, "main", "DP-1"), "the config file's display is not GUI-owned");
    expect(!deleteMonitorOverride(config, "main", "DP-1"), "the config file's display is not deleted");
    expect(createMonitorOverride(config, "main", "HDMI-A-1"), "a second display gets a table");
    expect(isOverrideOnlyMonitorOverride(config, "main", "HDMI-A-1"), "the second display's table is GUI-owned");

    // An override-only display keeps its table when its last key is cleared.
    const std::vector<std::string> thickness{"bar", "main", "monitor", "HDMI-A-1", "thickness"};
    expect(config.setOverride(thickness, std::int64_t{57}), "the second display's setting is written");
    expect(config.clearOverride(thickness), "the second display's setting is cleared");
    expect(!config.hasOverride(thickness), "the cleared setting is gone");
    expect(isOverrideOnlyMonitorOverride(config, "main", "HDMI-A-1"), "the emptied display table stays");
  }

  // A reload callback may add others, as a service that is built when its setting turns on does.
  {
    ConfigService config;
    std::string calls;
    config.addReloadCallback(
        kEverySetting,
        [&] {
          calls += 'a';
          if (calls == "a") {
            for (int i = 0; i < 100; ++i) {
              config.addReloadCallback(kEverySetting, [&calls] { calls += 'n'; }, "added");
            }
          }
        },
        "adding"
    );
    config.addReloadCallback(kEverySetting, [&calls] { calls += 'b'; }, "second");
    config.forceReload();
    expect(calls == "ab", "the callbacks present at the reload ran once, the added ones not yet");
    calls.clear();
    config.forceReload();
    expect(
        calls.starts_with("ab") && std::ranges::count(calls, 'n') == 100, "the added callbacks run at the next reload"
    );
  }

  // A write to one feature's settings reports that feature as changed and no other, at the root and in [shell].
  const std::filesystem::path featureRoot = root / "feature-change-case";
  writeFile(featureRoot / "config" / "andromeda" / "shell" / "config.toml", "");
  ::setenv("ANDROMEDA_CONFIG_HOME", (featureRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (featureRoot / "state").c_str(), 1);
  {
    ConfigService config;
    expect(config.setOverride({"idle", "keep_awake_on_lid"}, true), "idle setting is written");
    expect(config.lastChange().changed<IdleSettings>(), "an idle write changes idle");
    expect(!config.lastChange().changed<NotificationSettings>(), "an idle write leaves notification unchanged");
    expect(!config.lastChange().changed<ScreenshotSettings>(), "an idle write leaves screenshot unchanged");

    expect(config.setOverride({"notification", "show_app_name"}, false), "notification setting is written");
    expect(config.lastChange().changed<NotificationSettings>(), "a notification write changes notification");
    expect(!config.lastChange().changed<IdleSettings>(), "a notification write leaves idle unchanged");

    expect(config.setOverride({"shell", "screenshot", "annotate"}, true), "screenshot setting is written");
    expect(config.lastChange().changed<ScreenshotSettings>(), "a screenshot write changes screenshot");
    expect(!config.lastChange().changed<NotificationSettings>(), "a screenshot write leaves notification unchanged");
  }

  // Resetting the notification filters also gives back the order they have in config.toml.
  const std::filesystem::path filterRoot = root / "filter-reset-case";
  writeFile(
      filterRoot / "config" / "andromeda" / "shell" / "config.toml",
      "[notification]\nfilter_order = [\"a\", \"b\"]\n\n[notification.filter.a]\nmatch = \"a\"\n\n"
      "[notification.filter.b]\nmatch = \"b\"\n"
  );
  ::setenv("ANDROMEDA_CONFIG_HOME", (filterRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (filterRoot / "state").c_str(), 1);
  {
    ConfigService config;
    const auto names = [&config] {
      std::string all;
      for (const NotificationFilter& filter : notificationSettings(config.config()).filters) {
        all += filter.name;
      }
      return all;
    };
    const std::vector<std::string> filterPath{"notification", "filter"};
    std::vector<NotificationFilter> filters = notificationSettings(config.config()).filters;
    expect(names() == "ab", "the filters load in the order of config.toml");
    std::ranges::reverse(filters);
    expect(config.setOverride(filterPath, overrideRows(filters)), "a new filter order is written");
    expect(names() == "ba", "the new filter order is live");
    expect(config.clearOverride(filterPath), "the filters are reset");
    expect(names() == "ab", "a reset gives the filters their order back");
    expect(!config.hasOverride({"notification", "filter_order"}), "a reset leaves no order behind");
  }

  // A widget's and a plugin's own default changes nothing as an override: only their owners know the default.
  const std::filesystem::path defaultRoot = root / "default-value-case";
  writeFile(defaultRoot / "config" / "andromeda" / "shell" / "config.toml", "[widget.clock]\ntype = \"clock\"\n");
  writeFile(
      defaultRoot / "plugins" / "monitor" / "plugin.toml",
      "id = \"me/monitor\"\nname = \"Monitor\"\nversion = \"1.0.0\"\nplugin_api = 3\n"
      "[[setting]]\nkey = \"metric\"\ntype = \"string\"\nlabel_key = \"settings.metric.label\"\ndefault = \"cpu\"\n"
  );
  ::setenv("ANDROMEDA_CONFIG_HOME", (defaultRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (defaultRoot / "state").c_str(), 1);
  scripting::PluginRegistry::instance().setSources({defaultRoot / "plugins"});
  scripting::PluginRegistry::instance().ensureScanned();
  {
    ConfigService config;
    const std::vector<std::string> enabledPath{"widget", "clock", "enabled"};
    expect(config.setOverride(enabledPath, true), "a widget's default is written");
    expect(!config.hasEffectiveOverride(enabledPath), "a widget's default is no effective override");
    expect(config.setOverride(enabledPath, false), "another value is written");
    expect(config.hasEffectiveOverride(enabledPath), "another value of a widget setting is effective");

    const std::vector<std::string> metricPath{"plugin_settings", "me/monitor", "metric"};
    expect(config.setOverride(metricPath, std::string("cpu")), "a plugin's default is written");
    expect(!config.hasEffectiveOverride(metricPath), "a plugin's default is no effective override");
    expect(config.setOverride(metricPath, std::string("ram")), "another plugin value is written");
    expect(config.hasEffectiveOverride(metricPath), "another value of a plugin setting is effective");
  }

  // A widget that a reload finds wrong stays as it was, and only that widget.
  const std::filesystem::path restoreRoot = root / "restore-case";
  const auto restoreConfig = restoreRoot / "config" / "andromeda" / "shell" / "config.toml";
  const auto restoreText = [](std::string_view timezone, std::string_view gesture) {
    return std::format(
        "[widget.clock]\ntype = \"clock\"\ntimezone = \"{0}\"\n"
        "[widget.menu]\ntype = \"launcher\"\nactions = {{ {1} = \"none\" }}\n"
        "[widget.other]\ntype = \"spacer\"\nlength = {2}\n"
        "[desktop_widgets.widget.face]\ntype = \"clock\"\n[desktop_widgets.widget.face.settings]\ntimezone = \"{0}\"\n",
        timezone, gesture, gesture == "left" ? 10 : 20
    );
  };
  writeFile(restoreConfig, restoreText("Europe/Berlin", "left"));
  ::setenv("ANDROMEDA_CONFIG_HOME", (restoreRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (restoreRoot / "state").c_str(), 1);
  {
    ConfigService config;
    writeFile(restoreConfig, restoreText("Europe/Nowhere", "sideways"));
    config.forceReload();
    const auto& widgets = config.config().features.get<BarWidgets>().byName;
    expect(widgets.at("clock").getString("timezone", "") == "Europe/Berlin", "a bar clock keeps its last good zone");
    const auto& actions = widgets.at("menu").tables.at("actions");
    expect(actions.contains("left") && !actions.contains("sideways"), "an unknown gesture keeps the last good widget");
    expect(widgets.at("other").getDouble("length", 0.0) == 20.0, "a good widget beside them takes its new value");
    const auto& faces = config.config().features.get<DesktopWidgetsConfig>().widgets;
    const auto* zone =
        faces.size() == 1 ? std::get_if<std::string>(&faces.front().settings.at("timezone")) : nullptr;
    expect(zone != nullptr && *zone == "Europe/Berlin", "a placed clock keeps its last good zone");
  }

  // A lock screen layout write keeps only what the config files and the built-in values do not say.
  const std::filesystem::path layoutRoot = root / "lock-layout";
  writeFile(layoutRoot / "config" / "andromeda" / "shell" / "config.toml", "[lockscreen_widgets]\nenabled = true\n");
  ::setenv("ANDROMEDA_CONFIG_HOME", (layoutRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (layoutRoot / "state").c_str(), 1);
  {
    ConfigService config;
    LockscreenWidgetsConfig layout = config.config().features.get<LockscreenWidgetsConfig>();
    layout.grid.cellSize += 4;
    expect(widgets::setLockscreenWidgetsState(config, layout), "a lock screen layout writes");
    expect(config.hasOverride({"lockscreen_widgets", "grid"}), "what differs from the files is kept");
    expect(!config.hasOverride({"lockscreen_widgets", "enabled"}), "what the files say is not repeated");
    expect(!config.hasOverride({"lockscreen_widgets", "schema_version"}), "nor what is built in");
  }

  // A lock screen layout of a newer version is not written over.
  const std::filesystem::path newerRoot = root / "lock-newer";
  writeFile(
      newerRoot / "config" / "andromeda" / "shell" / "config.toml",
      std::format("[lockscreen_widgets]\nenabled = true\nschema_version = {}\n", kDesktopWidgetsSchemaVersion + 1)
  );
  ::setenv("ANDROMEDA_CONFIG_HOME", (newerRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (newerRoot / "state").c_str(), 1);
  {
    ConfigService config;
    LockscreenWidgetsConfig layout = config.config().features.get<LockscreenWidgetsConfig>();
    layout.grid.cellSize += 4;
    expect(!widgets::setLockscreenWidgetsState(config, layout), "a newer lock screen layout is not written");
    expect(!config.hasOverride({"lockscreen_widgets", "grid"}), "nothing of it is replaced");
  }

  // The writer runs its work in order: past this operation nothing writes under `root` any more.
  std::promise<void> written;
  andromeda::runFileOpAsync([&written] {
    written.set_value();
    return true;
  });
  written.get_future().wait();
  removeTree(root);

  if (g_failures == 0) {
    std::println("config_override_mutation_test passed");
    return 0;
  }
  return 1;
}
