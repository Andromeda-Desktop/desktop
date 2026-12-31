#include "bar/bar_settings.h"
#include "bar/island_lanes.h"
#include "config/config_migrations.h"
#include "config/config_service.h"
#include "protocols/toml.h"
#include "wayland/wayland_connection.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <print>
#include <string>
#include <string_view>
#include <vector>

namespace {

  int g_failures = 0;
  const toml::table kNoBase;
  int g_syntheticMigrationApplications = 0;

  void countSyntheticMigration(toml::table&, const toml::table&, andromeda::config::schema::Diagnostics&) {
    ++g_syntheticMigrationApplications;
  }

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "config_migration_test: FAIL: {}", message);
      ++g_failures;
    }
  }

  bool hasIssuePath(const andromeda::config::LegacyConfigIssues& issues, std::string_view path) {
    return std::ranges::any_of(issues, [path](const auto& issue) { return issue.path == path; });
  }

  void checkLockscreenThemeMigration() {
    // style maps to theme: classic -> andromeda, ryoku -> ryoku; the old key goes.
    toml::table classic = toml::parse("[lockscreen]\nstyle = \"classic\"\n");
    andromeda::config::LegacyConfigIssues issues;
    andromeda::config::normalizeLegacyConfig(classic, issues);
    expect(classic["lockscreen"]["theme"].value<std::string>() == "andromeda", "classic did not become andromeda");
    expect(!classic["lockscreen"]["style"], "style was kept next to theme");
    expect(hasIssuePath(issues, "lockscreen.style"), "style migration raised no issue");

    // The merged config never invents a theme: an unset key keeps the Andromeda default.
    toml::table unset = toml::parse("[bar.main]\nradius = 12\n");
    andromeda::config::LegacyConfigIssues unsetIssues;
    andromeda::config::normalizeLegacyConfig(unset, unsetIssues);
    expect(!unset["lockscreen"], "normalization invented a lockscreen theme");
    expect(unsetIssues.empty(), "an unset theme raised an issue");

    // An explicit theme wins over a leftover style.
    toml::table both = toml::parse("[lockscreen]\ntheme = \"andromeda\"\nstyle = \"ryoku\"\n");
    andromeda::config::LegacyConfigIssues bothIssues;
    andromeda::config::normalizeLegacyConfig(both, bothIssues);
    expect(both["lockscreen"]["theme"].value<std::string>() == "andromeda", "style overrode an explicit theme");

    // The Settings overrides file migrates without inventing a theme.
    toml::table sidecar = toml::parse("[lockscreen]\nstyle = \"classic\"\n");
    andromeda::config::schema::Diagnostics diag;
    (void)andromeda::config::applyPendingConfigMigrations(sidecar, kNoBase, 16, diag);
    expect(sidecar["lockscreen"]["theme"].value<std::string>() == "andromeda", "sidecar style was not migrated");
    // An overrides file from an older install (it records config_version) keeps the Ryoku look it had.
    toml::table oldSidecar = toml::parse("config_version = 16\n[dock]\nradius = 8\n");
    (void)andromeda::config::applyPendingConfigMigrations(oldSidecar, kNoBase, 16, diag);
    expect(oldSidecar["lockscreen"]["theme"].value<std::string>() == "ryoku", "an older install lost the Ryoku look");
    // A fresh overrides file (no version yet, all migrations run) keeps the Andromeda default.
    toml::table freshSidecar = toml::parse("[dock]\nradius = 8\n");
    (void)andromeda::config::applyPendingConfigMigrations(freshSidecar, kNoBase, 0, diag);
    expect(!freshSidecar["lockscreen"], "a fresh install was moved to Ryoku");
  }

  void checkLivePlacesMigration() {
    toml::table saved = toml::parse(R"(
      config_version = 26
      [bar.windows]
      start = ["weather"]
      center = ["start", "search_pill", "task_view", "windows_taskbar"]
      end = ["tray", "island_divider", "group:status", "control_center_button", "island_divider", "windows_clock", "notifications", "show_desktop"]
      [bar.edited]
      start = ["weather", "media"]
      center = ["start", "windows_taskbar"]
      end = ["tray", "island_divider", "group:status", "control_center_button", "island_divider", "windows_clock", "notifications", "show_desktop"]
      [bar.edited_center]
      start = ["weather"]
      center = ["start", "media", "windows_taskbar"]
      end = ["tray", "island_divider", "group:status", "control_center_button", "island_divider", "windows_clock", "notifications", "show_desktop"]
      [bar.edited_end]
      start = ["weather"]
      center = ["start", "windows_taskbar"]
      end = ["tray", "windows_clock"]
      [bar.other]
      start = ["weather"]
      center = ["clock"]
    )");
    andromeda::config::schema::Diagnostics diag;
    (void)andromeda::config::applyPendingConfigMigrations(saved, kNoBase, 26, diag);
    const auto first = [&saved](std::string_view bar) {
      return (*saved["bar"][bar]["start"].as_array())[0].value<std::string>().value_or("");
    };
    const auto& windows = *saved["bar"]["windows"]["start"].as_array();
    expect(windows[windows.size() - 1].value<std::string>() == "live_places", "a saved Windows layout kept its plain weather");
    expect(first("edited") == "weather", "a lane the user changed was rewritten");
    expect(first("edited_center") == "weather" && first("edited_end") == "weather", "a bar the user rearranged was rewritten");
    expect(first("other") == "weather", "another bar's weather was rewritten");
  }

  void checkToolsGroupMigration() {
    toml::table saved = toml::parse(R"(
      config_version = 29
      [bar.macos]
      start = ["brand", "macos_app"]
      center = []
      end = ["tray", "group:status", "launcher_button", "control_center_button", "macos_clock", "notifications"]
      [[bar.macos.capsule_group]]
      id = "status"
      members = ["status_network", "status_volume", "status_battery"]
      widget_spacing = 16
      [bar.edited]
      start = ["brand", "macos_app"]
      end = ["group:status", "tray"]
      [[bar.edited.capsule_group]]
      id = "status"
      members = ["status_network", "status_volume", "status_battery"]
      [bar.edited_start]
      start = ["brand", "macos_app", "media"]
      center = []
      end = ["tray", "group:status", "launcher_button", "control_center_button", "macos_clock", "notifications"]
      [[bar.edited_start.capsule_group]]
      id = "status"
      members = ["status_network", "status_volume", "status_battery"]
      [bar.edited_group]
      start = ["brand", "macos_app"]
      center = []
      end = ["tray", "group:status", "launcher_button", "control_center_button", "macos_clock", "notifications"]
      [[bar.edited_group.capsule_group]]
      id = "status"
      members = ["status_battery"]
    )");
    andromeda::config::schema::Diagnostics diag;
    (void)andromeda::config::applyPendingConfigMigrations(saved, kNoBase, 29, diag);
    const auto& end = *saved["bar"]["macos"]["end"].as_array();
    expect(end.size() == 9 && end[3].value<std::string>() == "group:tools", "a saved macOS bar got no tools group");
    expect(end[1].value<std::string>() == "live_capsules", "a saved macOS bar got no live capsules");
    const auto& groups = *saved["bar"]["macos"]["capsule_group"].as_array();
    expect(
        groups.size() == 2 && (*groups[1].as_table())["id"].value<std::string>() == "tools"
            && (*groups[1].as_table())["members"].as_array()->size() == 4
            && (*groups[1].as_table())["widget_spacing"].value<std::int64_t>() == 16,
        "the tools group was not saved with its members"
    );
    expect(saved["bar"]["edited"]["end"].as_array()->size() == 2, "a lane the user changed was rewritten");
    for (const std::string_view bar : {"edited_start", "edited_group"}) {
      expect(saved["bar"][bar]["end"].as_array()->size() == 6, "a bar the user rearranged got the tools group");
    }
  }

  // Steps `next` first numbered 29 to 32 stand at 34 to 37, because main has a step 29 of its own.
  void checkStepsThatMoved() {
    const std::string_view macos = R"(
      [bar.macos]
      start = ["brand", "macos_app"]
      center = []
      end = ["tray", "group:status", "launcher_button", "control_center_button", "macos_clock", "notifications"]
      [[bar.macos.capsule_group]]
      id = "status"
      members = ["status_network", "status_volume", "status_battery"]
    )";
    const auto endLane = [&macos](int version) {
      toml::table root = toml::parse(std::format("config_version = {}\n{}", version, macos));
      andromeda::config::schema::Diagnostics diag;
      const auto stored = andromeda::config::storedConfigVersion(root, diag);
      expect(stored.has_value() && !diag.hasErrors(), "a version `next` or main wrote was refused");
      const int applied = andromeda::config::applyPendingConfigMigrations(root, kNoBase, stored.value_or(0), diag);
      expect(applied == andromeda::config::currentConfigVersion(), "a moved step did not reach the current version");
      return root["bar"]["macos"]["end"].as_array()->size();
    };
    expect(endLane(28) == 9, "an update from a release missed the bar's new places");
    expect(endLane(29) == 9, "a file with main's step 29 missed the bar's new places");
    // On `next` this lane is one the user took the new symbols out of again.
    expect(endLane(30) == 6, "the tools came back on a computer that follows `next`");
    expect(endLane(31) == 6 && endLane(32) == 6, "the bar changed again on a computer that follows `next`");

    int last = 0;
    for (const auto& migration : andromeda::config::configMigrations()) {
      expect(migration.toVersion > last, "two steps share a number, or stand out of order");
      last = migration.toVersion;
    }
  }

  void checkDesktopLayoutBarsMigration() {
    toml::table saved = toml::parse(R"(
      config_version = 23
      [bar.windows]
      center = ["start", "windows_taskbar"]
      capsule_radius = 8.0
      padding = 0
      capsule_group = [{ id = "status", radius = 8.0, widget_spacing = 8 }, { id = "mine", radius = 8.0, widget_spacing = 8 }]
      [widget.control_center_button]
      cell_size = 32
      [bar.macos]
      start = ["brand", "macos_app"]
      capsule_radius = 8.0
      padding = 0
      [bar.edited]
      center = ["windows_taskbar"]
      capsule_radius = 6.0
      padding = 4
      [bar.other]
      start = ["clock"]
      capsule_radius = 8.0
    )");
    andromeda::config::schema::Diagnostics diag;
    (void)andromeda::config::applyPendingConfigMigrations(saved, kNoBase, 23, diag);
    const auto number = [&saved](std::string_view bar, std::string_view key) {
      return saved["bar"][bar][key].value<double>().value_or(-1.0);
    };
    expect(number("windows", "capsule_radius") == 12.0, "a saved taskbar kept its old corners");
    expect(number("windows", "padding") == 12.0, "a saved taskbar kept its flush end");
    expect(number("macos", "capsule_radius") == 12.0, "a saved menu bar kept its old corners");
    expect(number("macos", "padding") == 0.0, "a menu bar's own padding changed");
    const auto& groups = *saved["bar"]["windows"]["capsule_group"].as_array();
    expect(groups[0].as_table()->at("radius").value<double>() == 12.0, "the status group kept its old corners");
    expect(groups[0].as_table()->at("widget_spacing").value<int>() == 16, "the status symbols kept their old pitch");
    expect(
        groups[1].as_table()->at("radius").value<double>() == 8.0
            && groups[1].as_table()->at("widget_spacing").value<int>() == 8,
        "a user's own group changed"
    );
    const auto widget = saved["widget"];
    expect(widget["notifications"]["cell_size"].value<int>() == 40, "the taskbar bell kept its narrow cell");
    expect(widget["launcher_button"]["cell_size"].value<int>() == 16, "the menu bar search kept its wide cell");
    expect(widget["control_center_button"]["cell_size"].value<int>() == 32, "a user's cell size changed");
    expect(number("edited", "capsule_radius") == 6.0 && number("edited", "padding") == 4.0, "a user's value changed");
    expect(number("other", "capsule_radius") == 8.0, "a bar outside these layouts changed");
  }

  void checkPinnedSettingsKeepsItsPin() {
    toml::table pinned = toml::parse(
        "[dock]\npinned = [\"foot\", \"dev.noctalia.Noctalia\"]\n[widget.apps]\npinned = [\"dev.noctalia.Noctalia\"]\n"
    );
    andromeda::config::LegacyConfigIssues issues;
    andromeda::config::normalizeLegacyConfig(pinned, issues);
    expect(pinned["dock"]["pinned"][1].value<std::string>() == "dev.andromeda.Settings", "the dock lost Settings");
    expect(pinned["dock"]["pinned"][0].value<std::string>() == "foot", "another dock pin changed");
    expect(
        pinned["widget"]["apps"]["pinned"][0].value<std::string>() == "dev.andromeda.Settings", "a widget lost Settings"
    );
  }

  void checkVersionGating() {
    toml::table legacy = toml::parse("[lockscreen]\nstyle = \"classic\"\n");
    andromeda::config::schema::Diagnostics diag;
    const auto stored = andromeda::config::storedConfigVersion(legacy, diag);
    expect(stored == 0, "missing config_version was not treated as legacy version 0");
    const int applied = andromeda::config::applyPendingConfigMigrations(legacy, kNoBase, stored.value_or(0), diag);
    expect(applied == andromeda::config::currentConfigVersion(), "pending migration did not reach current version");
    expect(legacy["lockscreen"]["theme"].value<std::string>() == "andromeda", "sidecar migration did not run");

    toml::table current = toml::parse(std::format(
        "config_version = {}\n[lockscreen]\nstyle = \"classic\"\n", andromeda::config::currentConfigVersion()
    ));
    andromeda::config::schema::Diagnostics currentDiag;
    const auto currentStored = andromeda::config::storedConfigVersion(current, currentDiag);
    expect(currentStored == andromeda::config::currentConfigVersion(), "current config_version was not read");
    (void)andromeda::config::applyPendingConfigMigrations(current, kNoBase, currentStored.value_or(0), currentDiag);
    expect(!current["lockscreen"]["theme"], "current sidecar replayed a historical migration");

    toml::table invalid = toml::parse("config_version = \"one\"");
    andromeda::config::schema::Diagnostics invalidDiag;
    expect(
        !andromeda::config::storedConfigVersion(invalid, invalidDiag).has_value(), "invalid config_version was accepted"
    );
    expect(invalidDiag.hasErrors(), "invalid config_version did not produce an error");
    expect(invalidDiag.hasFatalErrors(), "invalid config_version was not document-fatal");

    toml::table future = toml::parse("config_version = 999");
    andromeda::config::schema::Diagnostics futureDiag;
    expect(
        !andromeda::config::storedConfigVersion(future, futureDiag).has_value(), "future config_version was accepted"
    );
    expect(futureDiag.hasErrors(), "future config_version did not produce an error");
    expect(futureDiag.hasFatalErrors(), "future config_version was not document-fatal");

    andromeda::config::schema::Diagnostics baseline;
    baseline.componentError("widget.clock.timezone", "widget.clock", "unknown timezone", "clock.timezone.unknown");
    andromeda::config::schema::Diagnostics candidate = baseline;
    candidate.error("accessibility.ui_scale", "expected a number", "config.type.number");
    const auto introduced = candidate.introducedErrorsComparedTo(baseline);
    expect(introduced.entries.size() == 1, "diagnostic comparison did not isolate the new error");
    expect(
        introduced.entries.front().path == "accessibility.ui_scale", "diagnostic comparison returned the wrong error"
    );
  }

  void checkReminderFingerprint() {
    const andromeda::config::LegacyConfigIssues first = {{1, "bar.main", "message"}};
    const andromeda::config::LegacyConfigIssues reordered = {
        {1, "bar.second", "message"},
        {1, "bar.main", "different display message"},
    };
    const andromeda::config::LegacyConfigIssues sameReordered = {
        {1, "bar.main", "message"},
        {1, "bar.second", "message"},
    };

    const std::string firstFingerprint = andromeda::config::legacyConfigIssueFingerprint(first);
    const std::string expandedFingerprint = andromeda::config::legacyConfigIssueFingerprint(reordered);
    expect(
        expandedFingerprint == andromeda::config::legacyConfigIssueFingerprint(sameReordered),
        "fingerprint depends on issue ordering or display message"
    );
    expect(
        andromeda::config::legacyConfigFingerprintHasNewIssues(expandedFingerprint, firstFingerprint),
        "new issue was not detected"
    );
    expect(
        !andromeda::config::legacyConfigFingerprintHasNewIssues(firstFingerprint, expandedFingerprint),
        "removing an issue was treated as introducing one"
    );

    constexpr std::int64_t kStart = 1'000'000;
    expect(
        !andromeda::config::legacyConfigReminderIntervalElapsed(
            kStart + andromeda::config::kLegacyConfigReminderIntervalSeconds - 1, kStart
        ),
        "reminder became due before three days"
    );
    expect(
        andromeda::config::legacyConfigReminderIntervalElapsed(
            kStart + andromeda::config::kLegacyConfigReminderIntervalSeconds, kStart
        ),
        "reminder was not due at three days"
    );
    expect(
        andromeda::config::legacyConfigReminderIntervalElapsed(kStart - 1, kStart),
        "backward clock change did not make the reminder due"
    );
  }

  void checkRegistryOrdering() {
    int previousVersion = 0;
    for (const auto& migration : andromeda::config::configMigrations()) {
      expect(migration.toVersion > previousVersion, "migration registry is out of order");
      expect(!migration.summary.empty(), "migration registry entry has no summary");
      expect(migration.apply != nullptr, "migration registry entry has no apply function");
      previousVersion = migration.toVersion;
    }
    expect(
        previousVersion == andromeda::config::currentConfigVersion(),
        "current config version does not match the registry"
    );
    // Stored files record version 17; a lower current version would reject them as "newer than supported".
    expect(andromeda::config::currentConfigVersion() >= 17, "current config version fell below stored files");
  }

  void checkLargeCurrentRegistrySkipsBodies() {
    std::vector<andromeda::config::ConfigMigration> migrations;
    migrations.reserve(100);
    for (int version = 1; version <= 100; ++version) {
      migrations.push_back({
          .toVersion = version,
          .summary = "synthetic migration",
          .apply = countSyntheticMigration,
      });
    }

    toml::table root;
    andromeda::config::schema::Diagnostics diag;
    g_syntheticMigrationApplications = 0;
    const int current = andromeda::config::applyPendingConfigMigrations(root, kNoBase, 100, diag, migrations);
    expect(current == 100, "synthetic current version changed");
    expect(g_syntheticMigrationApplications == 0, "current sidecar executed historical migration bodies");

    const int upgraded = andromeda::config::applyPendingConfigMigrations(root, kNoBase, 99, diag, migrations);
    expect(upgraded == 100, "synthetic upgrade did not reach the current version");
    expect(g_syntheticMigrationApplications == 1, "synthetic upgrade did not execute exactly one pending body");
  }

  void checkTaskbarCombineMigration() {
    toml::table root = toml::parse(
        "config_version = 17\n"
        "[widget.on]\ncombine_apps = true\n"
        "[widget.off]\ncombine_apps = false\n"
        "[widget.enum]\ncombine_apps = \"when_full\"\n"
        "[widget.other]\nrunning_bar = true\n"
    );
    andromeda::config::schema::Diagnostics diag;
    const int applied = andromeda::config::applyPendingConfigMigrations(root, kNoBase, 17, diag);
    expect(applied == andromeda::config::currentConfigVersion(), "combine migration did not reach current version");
    expect(root["widget"]["on"]["combine_apps"].value<std::string>() == "always", "true did not become always");
    expect(root["widget"]["off"]["combine_apps"].value<std::string>() == "never", "false did not become never");
    expect(root["widget"]["enum"]["combine_apps"].value<std::string>() == "when_full", "an enum value was rewritten");
    expect(!root["widget"]["other"]["combine_apps"], "a widget without the key gained one");
  }

  void checkAccentSourceMigration() {
    toml::table root = toml::parse("config_version = 19\n[theme]\naccent_source = \"color\"\n");
    andromeda::config::schema::Diagnostics diag;
    (void)andromeda::config::applyPendingConfigMigrations(root, kNoBase, 19, diag);
    expect(root["theme"]["accent_source"].value<std::string>() == "theme", "accent_source color did not become theme");
    toml::table wallpaper = toml::parse("config_version = 19\n[theme]\naccent_source = \"wallpaper\"\n");
    (void)andromeda::config::applyPendingConfigMigrations(wallpaper, kNoBase, 19, diag);
    expect(wallpaper["theme"]["accent_source"].value<std::string>() == "wallpaper", "accent_source wallpaper was rewritten");
    toml::table handWritten = toml::parse("[theme]\naccent_source = \"color\"\n");
    andromeda::config::LegacyConfigIssues issues;
    andromeda::config::normalizeLegacyConfig(handWritten, issues);
    expect(handWritten["theme"]["accent_source"].value<std::string>() == "theme", "config.toml color did not become theme");
    expect(hasIssuePath(issues, "theme.accent_source"), "config.toml color gave no reminder");
  }

  void checkChromeHideMigration() {
    toml::table root = toml::parse(
        "config_version = 23\n"
        "[bar.smart]\n"
        "smart_auto_hide = true\n"
        "auto_hide = true\n"
        "reserve_space = false\n"
        "auto_hide_delay_ms = 500\n"
        "show_on_workspace_switch = false\n"
        "[bar.auto]\n"
        "auto_hide = true\n"
        "smart_auto_hide = false\n"
        "[bar.off]\n"
        "auto_hide = false\n"
        "smart_auto_hide = false\n"
        "[bar.reserve_only]\n"
        "reserve_space = false\n"
        "[bar.explicit]\n"
        "hide = \"never\"\n"
        "auto_hide = true\n"
        "smart_auto_hide = true\n"
        "[bar.smart.monitor.\"DP-1\"]\n"
        "auto_hide = false\n"
        "[dock]\n"
        "smart_auto_hide = true\n"
        "auto_hide = true\n"
        "reserve_space = true\n"
        "[dock.monitor.laptop]\n"
        "auto_hide = true\n"
        "smart_auto_hide = false\n"
    );
    andromeda::config::schema::Diagnostics diag;
    const int applied = andromeda::config::applyPendingConfigMigrations(root, kNoBase, 23, diag);
    expect(applied == andromeda::config::currentConfigVersion(), "hide migration did not reach current version");
    expect(root["bar"]["smart"]["hide"].value<std::string>() == "covered", "smart did not win over auto");
    for (const char* key : {"auto_hide", "smart_auto_hide", "reserve_space", "auto_hide_delay_ms",
                            "show_on_workspace_switch"}) {
      expect(!root["bar"]["smart"][key], std::format("old key {} was not erased from bar.smart", key));
    }
    expect(root["bar"]["auto"]["hide"].value<std::string>() == "always", "auto_hide true did not become always");
    expect(root["bar"]["off"]["hide"].value<std::string>() == "never", "both false did not become never");
    expect(!root["bar"]["reserve_only"]["hide"], "reserve_space alone invented hide");
    expect(!root["bar"]["reserve_only"]["reserve_space"], "reserve_space alone was not erased");
    expect(root["bar"]["explicit"]["hide"].value<std::string>() == "never", "existing hide was overwritten");
    expect(!root["bar"]["explicit"]["auto_hide"], "old auto_hide stayed next to explicit hide");
    expect(!root["bar"]["explicit"]["smart_auto_hide"], "old smart_auto_hide stayed next to explicit hide");
    expect(
        root["bar"]["smart"]["monitor"]["DP-1"]["hide"].value<std::string>() == "covered",
        "monitor override did not inherit parent smart_auto_hide"
    );
    expect(root["dock"]["hide"].value<std::string>() == "covered", "dock smart did not win over auto");
    expect(!root["dock"]["reserve_space"], "dock reserve_space was not erased");
    expect(
        root["dock"]["monitor"]["laptop"]["hide"].value<std::string>() == "always",
        "dock monitor override smart=false auto=true did not become always"
    );

    const toml::table base = toml::parse(
        "[bar.smart_in_base]\n"
        "smart_auto_hide = true\n"
        "[bar.auto_in_base]\n"
        "auto_hide = true\n"
        "[dock]\n"
        "smart_auto_hide = true\n"
    );
    toml::table partial = toml::parse(
        "config_version = 23\n"
        "[bar.smart_in_base]\n"
        "auto_hide = false\n"
        "[bar.auto_in_base]\n"
        "smart_auto_hide = false\n"
        "[dock]\n"
        "auto_hide = true\n"
    );
    (void)andromeda::config::applyPendingConfigMigrations(partial, base, 23, diag);
    expect(
        partial["bar"]["smart_in_base"]["hide"].value<std::string>() == "covered",
        "override setting only auto_hide did not read smart_auto_hide from base"
    );
    expect(
        partial["bar"]["auto_in_base"]["hide"].value<std::string>() == "always",
        "override setting only smart_auto_hide did not read auto_hide from base"
    );
    expect(
        partial["dock"]["hide"].value<std::string>() == "covered",
        "dock override setting only auto_hide did not read smart_auto_hide from base"
    );

    toml::table handWritten = toml::parse(
        "[bar.main]\n"
        "auto_hide = true\n"
        "[bar.main.monitor.\"DP-2\"]\n"
        "smart_auto_hide = true\n"
        "[dock]\n"
        "auto_hide = false\n"
        "smart_auto_hide = false\n"
    );
    andromeda::config::LegacyConfigIssues issues;
    andromeda::config::normalizeLegacyConfig(handWritten, issues);
    expect(handWritten["bar"]["main"]["hide"].value<std::string>() == "always", "config.toml auto_hide did not migrate");
    expect(!handWritten["bar"]["main"]["auto_hide"], "config.toml auto_hide was not erased");
    expect(
        handWritten["bar"]["main"]["monitor"]["DP-2"]["hide"].value<std::string>() == "covered",
        "config.toml bar monitor smart_auto_hide did not migrate"
    );
    expect(handWritten["dock"]["hide"].value<std::string>() == "never", "config.toml dock did not migrate");
    expect(hasIssuePath(issues, "bar.main"), "config.toml bar.main gave no reminder");
    expect(hasIssuePath(issues, "bar.main.monitor.DP-2"), "config.toml bar monitor gave no reminder");
    expect(hasIssuePath(issues, "dock"), "config.toml dock gave no reminder");

    toml::table current = toml::parse(std::format(
        "config_version = {}\n[dock]\nauto_hide = true\n", andromeda::config::currentConfigVersion()
    ));
    (void)andromeda::config::applyPendingConfigMigrations(
        current, kNoBase, andromeda::config::currentConfigVersion(), diag
    );
    expect(!current["dock"]["hide"], "current sidecar replayed the hide migration");
  }

  void checkLockedScreenOffMigration() {
    const auto locked = [](std::string_view text, std::string_view rule, const toml::table& base = kNoBase) {
      toml::table root = toml::parse(text);
      andromeda::config::schema::Diagnostics diag;
      const auto stored = andromeda::config::storedConfigVersion(root, diag);
      (void)andromeda::config::applyPendingConfigMigrations(root, base, stored.value_or(0), diag);
      expect(!diag.hasErrors(), "locked screen-off migration produced an error");
      return root["idle"]["behavior"][rule]["locked_timeout"].value<double>();
    };
    // As Settings saved the defaults before version 28.
    const std::string_view saved = "config_version = 27\n"
                                   "[idle.behavior.screen-off]\naction = \"screen_off\"\npower = \"battery\"\ntimeout = 180.0\n"
                                   "[idle.behavior.screen-off-ac]\naction = \"screen_off\"\npower = \"ac\"\ntimeout = 600.0\n"
                                   "[idle.behavior.lock]\naction = \"lock\"\ntimeout = 600.0\n"
                                   "[idle.behavior.mine]\naction = \"screen_off\"\ntimeout = 900.0\n";
    expect(locked(saved, "screen-off") == 30.0, "the saved battery rule got no locked timeout");
    expect(locked(saved, "screen-off-ac") == 30.0, "the saved ac rule got no locked timeout");
    expect(!locked(saved, "lock").has_value(), "a lock rule got a locked timeout");
    expect(!locked(saved, "mine").has_value(), "a rule of the user's own got a locked timeout");

    const auto rule = [](std::string_view version, std::string_view keys) {
      return std::format("{}[idle.behavior.screen-off]\naction = \"screen_off\"\n{}", version, keys);
    };
    const std::string_view v27 = "config_version = 27\n";
    expect(locked(rule(v27, "timeout = 180\nlocked_timeout = 5.0\n"), "screen-off") == 5.0, "a set locked timeout changed");
    expect(!locked(rule(v27, "timeout = 20.0\n"), "screen-off").has_value(), "a sooner screen-off got later when locked");
    expect(!locked(rule(v27, "timeout = 0.0\n"), "screen-off").has_value(), "a rule that never runs came on when locked");
    expect(!locked(rule("config_version = 28\n", "timeout = 180.0\n"), "screen-off").has_value(), "ran again on version 28");
    expect(!locked(rule("", "timeout = 180.0\n"), "screen-off").has_value(), "a new file was migrated");

    const toml::table base = toml::parse("[idle.behavior.screen-off]\nlocked_timeout = 90.0\n");
    expect(!locked(rule(v27, "timeout = 180.0\n"), "screen-off", base).has_value(), "overrode config.toml's locked timeout");
  }

  void checkStatsMigration() {
    toml::table saved = toml::parse(R"(
      config_version = 37
      [bar.windows]
      start = ["live_places"]
      center = ["start", "search_pill", "task_view", "windows_taskbar"]
      end = ["tray", "group:tools", "island_divider", "group:status", "control_center_button", "island_divider", "windows_clock", "notifications", "show_desktop"]
      [bar.macos]
      start = ["brand", "macos_app"]
      center = []
      end = ["live_capsules", "tray", "group:tools", "group:status", "launcher_button", "control_center_button", "macos_clock", "notifications"]
      [bar.edited]
      start = ["live_places", "media"]
      center = ["start", "search_pill", "task_view", "windows_taskbar"]
      end = ["tray", "windows_clock"]
      [bar.edited_macos]
      start = ["brand", "macos_app"]
      center = []
      end = ["tray", "live_capsules", "macos_clock"]
    )");
    andromeda::config::schema::Diagnostics diag;
    (void)andromeda::config::applyPendingConfigMigrations(saved, kNoBase, 37, diag);
    const auto lane = [&saved](std::string_view bar, std::string_view key) { return saved["bar"][bar][key].as_array(); };
    expect((*lane("windows", "start"))[0].value<std::string>() == "stats" && lane("windows", "start")->size() == 2,
           "a saved Windows layout got no numbers");
    expect((*lane("macos", "end"))[0].value<std::string>() == "stats" && lane("macos", "end")->size() == 9,
           "a saved macOS layout got no numbers");
    expect((*lane("edited", "start"))[0].value<std::string>() == "live_places", "a lane the user changed got the numbers");
    expect(lane("edited_macos", "end")->size() == 3, "a macOS bar the user rearranged got the numbers");
  }

  void checkKeyboardButtonMigration() {
    const std::string_view tools = "capsule_group = [{ id = \"tools\", members = [\"shelf\", \"clipboard\", \"screenshot\"] }]";
    toml::table saved = toml::parse(std::format(
        R"(
      config_version = 42
      [bar.windows]
      start = ["stats", "live_places"]
      center = ["start", "search_pill", "task_view", "windows_taskbar"]
      end = ["tray", "group:tools", "island_divider", "typing_language", "group:status", "control_center_button", "island_divider", "windows_clock", "notifications", "show_desktop"]
      {0}
      [bar.macos]
      start = ["brand", "macos_app"]
      center = []
      end = ["stats", "live_capsules", "tray", "group:tools", "group:status", "launcher_button", "control_center_button", "macos_clock", "notifications"]
      {0}
      [bar.edited]
      start = ["brand", "macos_app"]
      center = []
      end = ["group:tools", "macos_clock"]
      {0}
      [bar.edited_group]
      start = ["brand", "macos_app"]
      center = []
      end = ["live_capsules", "tray", "group:tools", "group:status", "launcher_button", "control_center_button", "macos_clock", "notifications"]
      capsule_group = [{{ id = "tools", members = ["shelf", "screenshot"] }}]
    )",
        tools
    ));
    andromeda::config::schema::Diagnostics diag;
    (void)andromeda::config::applyPendingConfigMigrations(saved, kNoBase, 42, diag);
    const auto members = [&saved](std::string_view bar) {
      return (*(*saved["bar"][bar]["capsule_group"].as_array())[0].as_table())["members"].as_array();
    };
    for (const std::string_view bar : {"windows", "macos"}) {
      expect(
          members(bar)->size() == 4 && members(bar)->back().value<std::string>() == "on_screen_keyboard",
          "a saved layout got no keyboard button"
      );
    }
    expect(members("edited")->size() == 3, "a bar the user rearranged got the keyboard button");
    expect(members("edited_group")->size() == 2, "a group the user changed got the keyboard button");
  }

  void checkPlainMenuBarMigration() {
    const std::string_view lanes = R"(
      start = ["brand", "macos_app"]
      center = []
      end = ["stats", "live_capsules", "tray", "group:tools", "group:status", "launcher_button", "control_center_button", "macos_clock", "notifications"]
    )";
    const auto migrated = [](const std::string& text, int version, const toml::table& base = kNoBase) {
      toml::table root = toml::parse(std::format("config_version = {}\n{}", version, text));
      andromeda::config::schema::Diagnostics diag;
      (void)andromeda::config::applyPendingConfigMigrations(root, base, version, diag);
      expect(!diag.hasErrors(), "the menu bar migration produced an error");
      return root;
    };
    const auto stats = [](const toml::table& root) { return root["widget"]["stats"]["enabled"].value<bool>(); };
    const auto capsules = [](const toml::table& root) {
      return root["widget"]["live_capsules"]["show_at_rest"].value<bool>();
    };
    const std::string bar = std::format("[bar.default]\n{}", lanes);

    const toml::table saved = migrated(bar, 39);
    expect(stats(saved) == false, "a saved menu bar kept its numbers");
    expect(capsules(saved) == false, "a saved menu bar kept its capsules at rest");
    expect(saved["bar"]["default"]["end"].as_array()->size() == 9, "the lanes of a saved menu bar changed");

    // With the typing language, and from before the numbers: the older steps add what this one turns off.
    std::string language = bar;
    language.replace(language.find("\"group:status\""), 0, "\"typing_language\", ");
    expect(stats(migrated(language, 39)) == false, "a menu bar with a typing language kept its numbers");
    const std::string old = "[bar.default]\nstart = [\"brand\", \"macos_app\"]\ncenter = []\n"
                            "end = [\"tray\", \"group:tools\", \"group:status\", \"launcher_button\", "
                            "\"control_center_button\", \"macos_clock\", \"notifications\"]\n";
    expect(stats(migrated(old, 35)) == false && capsules(migrated(old, 35)) == false, "an older menu bar got pills");

    // What the user chose stays: a value of their own, another lane, another layout, a second bar.
    const toml::table own = migrated(bar + "[widget.stats]\nenabled = true\n", 39);
    expect(stats(own) == true && capsules(own) == false, "the user's own switch changed");
    const toml::table base = toml::parse("[widget.stats]\nenabled = true\n");
    expect(!stats(migrated(bar, 39, base)).has_value(), "config.toml's own switch was overridden");
    std::string moved = bar;
    moved.replace(moved.find("\"tray\", "), 8, "");
    expect(!stats(migrated(moved, 39)).has_value(), "a menu bar the user rearranged lost its numbers");
    expect(!stats(migrated("[bar.default]\nend = [\"stats\", \"clock\"]\n", 39)).has_value(),
           "another layout lost its numbers");
    expect(!stats(migrated(bar + "[bar.second]\nposition = \"bottom\"\n", 39)).has_value(),
           "the second bar lost its numbers");
    expect(!stats(migrated(bar, 39, toml::parse("[bar.second]\nposition = \"bottom\"\n"))).has_value(),
           "config.toml's second bar lost its numbers");
    expect(stats(migrated("[bar]\norder = [\"default\"]\n" + bar, 39, toml::parse("[bar.default]\n"))) == false,
           "the order of the bars counted as a bar");
    expect(!stats(migrated(bar, 40)).has_value(), "ran again on version 40");
  }

  void checkDockPlaceMigration() {
    const auto place = [](std::string_view text) {
      toml::table root = toml::parse(text);
      andromeda::config::schema::Diagnostics diag;
      const auto stored = andromeda::config::storedConfigVersion(root, diag);
      (void)andromeda::config::applyPendingConfigMigrations(root, toml::table{}, stored.value_or(0), diag);
      expect(!diag.hasErrors(), "the dock place migration produced an error");
      return root["dock"]["place"].value<std::string>();
    };
    const std::string_view bottom = "[bar.default]\nposition = \"bottom\"\n";
    expect(place(std::format("config_version = 31\n{}", bottom)) == "edge", "a dock beside a bottom panel moved into it");
    expect(place("config_version = 31\n[bar.default.monitor.side]\nposition = \"bottom\"\n") == "edge",
           "a dock beside one display's bottom panel moved into it");
    expect(!place("config_version = 31\n[bar.default]\nposition = \"top\"\n").has_value(), "a top panel wrote a place");
    expect(!place(bottom).has_value(), "a new setup was migrated");
    expect(!place(std::format("config_version = 32\n{}", bottom)).has_value(), "ran again on a file `next` wrote");
    expect(!place(std::format("config_version = 37\n{}", bottom)).has_value(), "ran again on version 37");
    expect(place(std::format("config_version = 29\n{}", bottom)) == "edge", "a file main wrote skipped the dock's place");
    expect(place(std::format("config_version = 31\n{}[dock]\nplace = \"panel\"\n", bottom)) == "panel", "a chosen place changed");
  }

  void checkKeyboardOpenMigration() {
    const auto migrated = [](std::string_view keys, int version = 28) {
      toml::table root = toml::parse(std::format("config_version = {}\n[on_screen_keyboard]\n{}", version, keys));
      andromeda::config::schema::Diagnostics diag;
      (void)andromeda::config::applyPendingConfigMigrations(root, kNoBase, version, diag);
      expect(!root["on_screen_keyboard"]["open_on_touch"], "open_on_touch survived the migration");
      return root["on_screen_keyboard"]["open"].value<std::string>();
    };
    expect(migrated("open_on_touch = true\n") == "touch", "a switch that was on did not become touch");
    expect(migrated("open_on_touch = false\n") == "never", "a switch that was off did not become never");
    expect(migrated("open_on_touch = false\nopen = \"click\"\n") == "click", "a chosen value was overwritten");
    expect(!migrated("design = \"pocket\"\n").has_value(), "a file without the switch gained a value");
    expect(migrated("open_on_touch = false\n", 38) == "never", "a file `next` wrote kept the old switch");

    toml::table handWritten = toml::parse("[on_screen_keyboard]\nopen_on_touch = false\n");
    andromeda::config::LegacyConfigIssues issues;
    andromeda::config::normalizeLegacyConfig(handWritten, issues);
    expect(handWritten["on_screen_keyboard"]["open"].value<std::string>() == "never", "config.toml was not migrated");
    expect(hasIssuePath(issues, "on_screen_keyboard.open_on_touch"), "config.toml open_on_touch gave no reminder");
  }

  void checkKeyboardLookMigration() {
    const auto look = [](std::string_view value) {
      toml::table root = toml::parse(std::format("config_version = 40\n[on_screen_keyboard]\nlook = \"{}\"\n", value));
      andromeda::config::schema::Diagnostics diag;
      (void)andromeda::config::applyPendingConfigMigrations(root, kNoBase, 40, diag);
      expect(!diag.hasErrors(), "the keyboard look migration produced an error");
      return root["on_screen_keyboard"]["look"].value<std::string>();
    };
    expect(!look("backlit").has_value() && !look("clear").has_value(), "a look that is gone survived the migration");
    expect(look("dots") == "dots", "a look the user picked changed");

    toml::table handWritten = toml::parse("[on_screen_keyboard]\nlook = \"clear\"\ndesign = \"pocket\"\n");
    andromeda::config::LegacyConfigIssues issues;
    andromeda::config::normalizeLegacyConfig(handWritten, issues);
    expect(!handWritten["on_screen_keyboard"]["look"], "config.toml was not migrated");
    expect(handWritten["on_screen_keyboard"]["design"].value<std::string>() == "pocket", "config.toml lost another key");
    expect(issues.empty(), "a look that is gone gave a reminder");
  }

  void checkLockEyeMigration() {
    const auto migrated = [](std::string_view text, const toml::table& base = kNoBase) {
      toml::table root = toml::parse(text);
      andromeda::config::schema::Diagnostics diag;
      (void)andromeda::config::applyPendingConfigMigrations(root, base, 39, diag);
      expect(!diag.hasErrors(), "the lock eye migration produced an error");
      return root;
    };
    expect(!migrated("[dock]\nradius = 8\n")["lockscreen"], "an untouched logo wrote a setting");
    const toml::table on = migrated("[lockscreen]\nlogo = true\n");
    expect(on["lockscreen"]["logo"].value<bool>() == true && on["lockscreen"].as_table()->size() == 1,
           "a logo that was switched on changed");
    const toml::table off = migrated("[lockscreen]\nlogo = false\n");
    expect(off["lockscreen"]["logo"].value<bool>() == false, "a logo that was switched off came on");
    expect(off["lockscreen"]["logo_on_login"].value<bool>() == false, "the login screen's logo came back on");
    expect(off["lockscreen"]["eye"].value<bool>() == false, "a logo that was switched off brought the eye");
    const toml::table base = toml::parse("[lockscreen]\nlogo = false\n");
    expect(migrated("[dock]\nradius = 8\n", base)["lockscreen"]["logo_on_login"].value<bool>() == false,
           "a logo off in config.toml came back on the login screen");
    expect(!migrated("[lockscreen]\nlogo = true\n", base)["lockscreen"]["eye"], "a saved logo lost to config.toml's");

    // A file from before the menu bar's step runs both; one that already ran it still gets this one.
    const std::string both = "[lockscreen]\nlogo = false\n[bar.default]\nstart = [\"brand\", \"macos_app\"]\n"
                             "center = []\nend = [\"stats\", \"live_capsules\", \"tray\", \"group:tools\", "
                             "\"group:status\", \"launcher_button\", \"control_center_button\", \"macos_clock\", "
                             "\"notifications\"]\n";
    for (const int version : {39, 40}) {
      toml::table root = toml::parse(both);
      andromeda::config::schema::Diagnostics diag;
      const int reached = andromeda::config::applyPendingConfigMigrations(root, kNoBase, version, diag);
      expect(reached == 43 && !diag.hasErrors(), "a file did not reach version 43");
      expect(root["lockscreen"]["eye"].value<bool>() == false, "the lock eye's step was skipped");
      expect(
          root["widget"]["stats"]["enabled"].value<bool>().has_value() == (version == 39),
          "the menu bar's step ran on the wrong version"
      );
    }
  }

  void checkPluginSourcesMigration() {
    const auto migrate = [](std::string_view text, const toml::table& base) {
      toml::table root = toml::parse(text);
      andromeda::config::schema::Diagnostics diag;
      (void)andromeda::config::applyPendingConfigMigrations(root, base, 26, diag);
      return root;
    };
    const auto sourceCount = [](const toml::table& root) {
      const auto* sources = root["plugins"]["source"].as_array();
      return sources != nullptr ? sources->size() : 0U;
    };

    const toml::table used = migrate(
        "config_version = 26\n[plugins]\nenabled = [\"noctalia/notes\"]\nauto_update = \"official\"\n", kNoBase
    );
    expect(sourceCount(used) == 2, "enabled plugins lost the sources they came from");
    expect(used["plugins"]["auto_update"].value<std::string>() == "none", "auto_update still names the removed source");

    const toml::table enabledInBase = toml::parse("[plugins]\nenabled = [\"noctalia/notes\"]\n");
    expect(sourceCount(migrate("config_version = 26\n", enabledInBase)) == 2, "plugins enabled in config.toml lost their sources");

    expect(sourceCount(migrate("config_version = 26\n[plugins]\nenabled = []\n", kNoBase)) == 0,
           "a setup without plugins got the old sources");
    expect(sourceCount(migrate("[plugins]\nenabled = [\"me/mine\"]\n", kNoBase)) == 0, "a new file got the old sources");

    const toml::table own = migrate(
        "config_version = 26\n[plugins]\nenabled = [\"me/mine\"]\n"
        "[[plugins.source]]\nname = \"mine\"\nkind = \"path\"\nlocation = \"/tmp/plugins\"\n",
        kNoBase
    );
    expect(sourceCount(own) == 1, "the user's own source list changed");
  }

  void checkHiddenCenterWidgetsMigration() {
    toml::table root = toml::parse(
        "config_version = 21\n"
        "[bar.islands]\ncenter = [\"windows_clock\"]\nend = [\"tray\"]\n"
        "[bar.islands.monitor.\"DP-2\"]\ncenter = [\"clock\"]\n"
        "[bar.full]\nislands = false\ncenter = [\"clock\"]\n"
    );
    andromeda::config::schema::Diagnostics diag;
    (void)andromeda::config::applyPendingConfigMigrations(root, kNoBase, 21, diag);
    expect(!root["bar"]["islands"]["center"], "a hidden center lane on an islands bar was kept");
    expect(!root["bar"]["islands"]["monitor"]["DP-2"]["center"], "a hidden monitor center lane was kept");
    expect(root["bar"]["islands"]["end"].as_array() != nullptr, "the end lane was removed with the center lane");
    expect(root["bar"]["full"]["center"].as_array() != nullptr, "a visible center lane on a full bar was removed");

    // config.toml makes the bar a full bar: its center lane showed, and stays.
    toml::table fullInBase = toml::parse("config_version = 21\n[bar.main]\ncenter = [\"clock\"]\n");
    const toml::table base = toml::parse("[bar.main]\nislands = false\n");
    (void)andromeda::config::applyPendingConfigMigrations(fullInBase, base, 21, diag);
    expect(fullInBase["bar"]["main"]["center"].as_array() != nullptr, "a full bar from config.toml lost its center lane");

    // The overrides file wins over config.toml: an islands bar there loses its center lane.
    toml::table islandsOverBase = toml::parse("config_version = 21\n[bar.main]\nislands = true\ncenter = [\"clock\"]\n");
    (void)andromeda::config::applyPendingConfigMigrations(islandsOverBase, base, 21, diag);
    expect(!islandsOverBase["bar"]["main"]["center"], "islands = true in the overrides file kept a hidden center lane");

    // A new overrides file has no config_version yet: its center widgets were added on a build that shows them.
    toml::table fresh = toml::parse("[bar.islands]\ncenter = [\"windows_clock\"]\n");
    (void)andromeda::config::applyPendingConfigMigrations(fresh, kNoBase, 0, diag);
    expect(fresh["bar"]["islands"]["center"].as_array() != nullptr, "a new file lost its center widgets");

    // A file already at the current version is left alone.
    toml::table current = toml::parse(
        std::format("config_version = {}\n[bar.islands]\ncenter = [\"clock\"]\n", andromeda::config::currentConfigVersion())
    );
    (void)andromeda::config::applyPendingConfigMigrations(current, kNoBase, andromeda::config::currentConfigVersion(), diag);
    expect(current["bar"]["islands"]["center"].as_array() != nullptr, "the migration ran again on a current file");
  }

  const std::vector<std::string> kPreviousDefaultEnd = {
      "tray", "island_network", "island_bluetooth", "island_battery", "notifications", "island_divider",
      "control_center_button"
  };
  const std::vector<std::string> kDefaultIslandEnd = {
      "tray", "shelf", "clipboard", "screenshot", "on_screen_keyboard", "island_break", "typing_language", "island_network",
      "island_bluetooth", "island_volume", "island_battery", "notifications", "control_center_button"
  };

  BarConfig resolveBar(const BarConfig& base) {
    const WaylandOutput output;
    return barForOutput(base, output, 1.0F);
  }

  void checkDefaultIslandEndLane() {
    const BarConfig resolved = resolveBar(BarConfig{});
    expect(resolved.islands, "the default bar is not an islands bar");
    expect(resolved.endWidgets == kDefaultIslandEnd, "the default end lane is not the tools island and the status island");
    const std::vector<std::string> start = {"launcher_button", "island_workspaces", "island_break", "island_app"};
    expect(resolved.startWidgets == start, "the default start lane changed");
  }

  void checkPreviousDefaultEndLaneUpgrades() {
    BarConfig saved;
    saved.endWidgets = kPreviousDefaultEnd;
    expect(
        resolveBar(saved).endWidgets == kDefaultIslandEnd, "a saved previous-default end lane was not upgraded"
    );

    BarConfig divided;
    divided.endWidgets = {"tray", "island_break", "island_network", "island_bluetooth", "island_volume",
                          "island_battery", "notifications", "island_divider", "control_center_button"};
    expect(resolveBar(divided).endWidgets == kDefaultIslandEnd, "a saved end lane with the old hairline was not upgraded");

    // The untouched bar in one piece has lanes of its own, which end with the clock.
    BarConfig whole;
    whole.islands = false;
    whole.endWidgets = kPreviousDefaultEnd;
    expect(
        resolveBar(whole).endWidgets == island_lanes::kWholeEnd,
        "a saved end lane of a bar in one piece was not upgraded"
    );

    BarConfig customStart;
    customStart.startWidgets = {"clock"};
    customStart.endWidgets = kPreviousDefaultEnd;
    const BarConfig resolved = resolveBar(customStart);
    // It got the volume symbol and the keyboard's button before the tools came, and gets nothing more.
    const std::vector<std::string> kept{"tray", "island_break", "typing_language", "island_network", "island_bluetooth", "island_volume",
                                        "island_battery", "notifications", "on_screen_keyboard", "island_divider",
                                        "control_center_button"};
    expect(resolved.endWidgets == kept, "a bar with a custom start lane got the tools");
    expect(resolved.startWidgets == std::vector<std::string>{"clock"}, "the upgrade rewrote a custom start lane");
  }

  void checkCustomEndLaneUntouched() {
    BarConfig custom;
    custom.endWidgets = {"clock", "tray"};
    expect(
        resolveBar(custom).endWidgets == std::vector<std::string>({"clock", "tray"}),
        "a custom end lane was rewritten"
    );

    BarConfig flat;
    flat.islands = false;
    flat.endWidgets = {"clock", "tray"};
    expect(
        resolveBar(flat).endWidgets == std::vector<std::string>({"clock", "tray"}),
        "a custom end lane of a bar in one piece was rewritten"
    );
  }

  void checkRetiredLookKeysMigration() {
    toml::table root = toml::parse(
        "config_version = 24\n"
        "[shell]\nshow_close_buttons = false\npopup_shadows = false\nbutton_borders = true\n"
        "card_borders = false\ninput_borders = true\npopup_borders = true\n"
        "[shell.shadow]\ndirection = \"up_left\"\nalpha = 0.4\n"
        "[shell.panel]\nfloating_layer = \"top\"\nborders = false\nlauncher_placement = \"attached\"\n"
        "launcher_position = \"center\"\nfloating_offset = 12\ncontrol_center_placement = \"floating\"\n"
        "open_near_click_control_center = false\n"
        "[osd]\nborder = true\n"
        "[theme]\nsync_color_scheme = false\ntoolkit_themes = false\n"
        "[dock]\nlayer = \"overlay\"\nshow_instance_count = false\nmain_axis_padding = 4\n"
        "radius_top_left = 10\nborder_width = 2.0\nshadow = false\nactive_scale = 1.2\n"
        "[dock.monitor.DP-1]\nlayer = \"overlay\"\ninactive_opacity = 0.5\n"
        "[bar.main]\nlayer = \"overlay\"\nfont_scale = 1.2\nmargin_opposite_edge = 4\nradius = 12\n"
        "concave_edge_corners = false\nborder = \"#112233\"\ncontact_shadow = true\npanel_overlap = 2\n"
        "font_family = \"Inter\"\nfont_weight = 600\ncolor = \"#ffffff\"\nicon_color = \"#aaaaaa\"\n"
        "hover_highlight = false\ncapsule = true\ncapsule_fill = \"#000000\"\nmargin_ends = 80\n"
        "[bar.main.dead_zone]\nclick_through = true\n"
        "[bar.main.dead_zone.actions]\nleft = \"exec true\"\n"
        "[bar.main.monitor.DP-1]\nfont_scale = 1.1\ncapsule_opacity = 0.5\n"
        "[bar.main.monitor.DP-1.dead_zone]\nclick_through = true\n"
        "[widget.clock]\nanchor = true\nfont_scale = 1.2\ncapsule_radius = 4\nscroll_repeat = \"steps\"\n"
        "scale = 1.1\ncapsule_fill = \"#000000\"\n"
        "[widget.windows_taskbar]\ncapsule_radius = 4\nicon_color = \"#aaaaaa\"\n"
        "[widget.pills]\ntype = \"workspaces\"\ncapsule_radius = 4\n"
        "[widget.meter]\ntype = \"me/monitor:summary\"\nfont_family = \"Inter\"\n"
        "[widget.named]\nfont_weight = 700\ncapsule_radius = 4\n"
    );
    const toml::table widgetBase = toml::parse("[widget.named]\ntype = \"taskbar\"\n");
    andromeda::config::schema::Diagnostics diag;
    const int version = andromeda::config::applyPendingConfigMigrations(root, widgetBase, 24, diag);
    expect(version == andromeda::config::currentConfigVersion(), "retired look keys migration did not advance version");
    expect(!diag.hasErrors(), "retired look keys migration produced an error");
    expect(root["shell"]["borders"].value<bool>() == false, "any false old border key must set shell.borders = false");
    expect(!root["shell"]["button_borders"] && !root["shell"]["card_borders"], "old shell border keys were not erased");
    expect(!root["osd"]["border"], "osd.border was not erased");
    expect(!root["shell"]["show_close_buttons"] && !root["shell"]["popup_shadows"], "retired shell keys were not erased");
    expect(!root["shell"]["shadow"]["direction"] && root["shell"]["shadow"]["alpha"].value<double>() == 0.4, "shadow migration mismatch");
    expect(!root["shell"]["panel"]["floating_layer"] && !root["shell"]["panel"]["borders"], "retired panel keys were not erased");
    expect(root["shell"]["panel"]["launcher_position"].value<std::string>() == "center", "layout data key was erased");
    expect(root["shell"]["panel"]["open_near_click_control_center"].value<bool>() == false, "kept panel key was erased");
    expect(!root["dock"]["layer"] && !root["dock"]["shadow"] && !root["dock"]["active_scale"], "retired dock keys were not erased");
    expect(!root["dock"]["monitor"]["DP-1"]["layer"], "retired dock monitor key was not erased");
    expect(!root["bar"]["main"]["layer"], "retired bar.layer was not erased");
    expect(!root["theme"]["sync_color_scheme"] && root["theme"]["toolkit_themes"].value<bool>() == false, "theme migration mismatch");
    expect(root["bar"]["main"]["margin_ends"].value<std::int64_t>() == 80, "bar layout data key was erased");
    expect(!root["bar"]["main"]["font_scale"] && !root["bar"]["main"]["dead_zone"], "retired bar keys were not erased");
    expect(!root["bar"]["main"]["monitor"]["DP-1"]["dead_zone"], "retired bar monitor dead_zone was not erased");
    expect(
        !root["widget"]["clock"]["anchor"]
            && !root["widget"]["clock"]["font_scale"]
            && !root["widget"]["clock"]["capsule_radius"]
            && !root["widget"]["clock"]["scroll_repeat"],
        "retired widget keys were not erased"
    );
    expect(root["widget"]["clock"]["scale"] && root["widget"]["clock"]["capsule_fill"], "kept widget keys were erased");
    expect(
        root["widget"]["windows_taskbar"]["capsule_radius"] && !root["widget"]["windows_taskbar"]["icon_color"],
        "a seeded taskbar without a type did not keep only its capsule_radius"
    );
    expect(root["widget"]["pills"]["capsule_radius"].is_value(), "workspaces capsule_radius was erased");
    expect(
        root["widget"]["named"]["capsule_radius"] && !root["widget"]["named"]["font_weight"],
        "the widget type from the base config was not used"
    );
    expect(root["widget"]["meter"]["font_family"].is_value(), "a plugin manifest's own key was erased");
    expect(andromeda::config::isRetiredConfigPath("widget.clock.anchor"), "isRetiredConfigPath missed widget key");
    expect(!andromeda::config::isRetiredConfigPath("widget.clock.scale"), "widget.scale should not be retired");

    expect(andromeda::config::isRetiredConfigPath("shell.show_close_buttons"), "isRetiredConfigPath missed shell key");
    expect(andromeda::config::isRetiredConfigPath("shell.shadow.direction"), "isRetiredConfigPath missed shell.shadow.direction");
    expect(andromeda::config::isRetiredConfigPath("shell.shelf"), "isRetiredConfigPath missed the Shelf's look");
    expect(andromeda::config::isRetiredConfigPath("dock.monitor.DP-1.active_scale"), "isRetiredConfigPath missed dock monitor key");
    expect(andromeda::config::isRetiredConfigPath("bar.main.monitor.DP-1.dead_zone.actions.left"), "isRetiredConfigPath missed bar dead_zone action");
    expect(andromeda::config::isRetiredConfigPath("bar.main.monitor.DP-1.layer"), "isRetiredConfigPath missed bar monitor layer");
    expect(andromeda::config::isRetiredConfigPath("theme.sync_color_scheme"), "isRetiredConfigPath missed theme key");
    expect(!andromeda::config::isRetiredConfigPath("bar.main.margin_ends"), "bar.main.margin_ends should not be retired");
    expect(!andromeda::config::isRetiredConfigPath("shell.unknown_typo"), "isRetiredConfigPath matched unknown typo");

    toml::table opacity = toml::parse(
        "config_version = 24\n"
        "[bar.bare]\nbackground_opacity = 0.0\n"
        "[bar.glassy]\nbackground_opacity = 0.5\nislands = false\n"
        "[bar.pills]\nbackground_opacity = 0.0\n"
        "[bar.pills.monitor.DP-1]\nbackground_opacity = 0.2\n"
    );
    const toml::table opacityBase = toml::parse("[bar.bare]\nislands = false\n");
    (void)andromeda::config::applyPendingConfigMigrations(opacity, opacityBase, 24, diag);
    expect(!opacity["bar"]["bare"]["background_opacity"] && !opacity["bar"]["glassy"]["background_opacity"]
               && !opacity["bar"]["pills"]["monitor"]["DP-1"]["background_opacity"],
           "background_opacity was not erased");
    expect(opacity["bar"]["bare"]["solid_opacity"].value<double>() == 0.0, "a bare bar lost its missing surface");
    expect(!opacity["bar"]["glassy"]["solid_opacity"] && !opacity["bar"]["pills"]["solid_opacity"],
           "a bar with a surface must follow Glass Tint");

    toml::table allTrue = toml::parse(
        "config_version = 24\n"
        "[shell]\nbutton_borders = true\ncard_borders = true\ninput_borders = true\npopup_borders = true\n"
        "[osd]\nborder = true\n"
    );
    (void)andromeda::config::applyPendingConfigMigrations(allTrue, kNoBase, 24, diag);
    expect(!allTrue["shell"]["borders"], "shell.borders must stay unset when no old border key was false");

    toml::table retiredRest = toml::parse(
        "config_version = 24\n"
        "[wallpaper]\ntransition_duration = 800\nedge_smoothness = 0.5\n"
        "[wallpaper.automation]\nrecursive = true\npause_on_fullscreen = true\n"
        "[shell.launcher]\nshow_navigation_labels = false\nprovider_prefix = \".\"\n"
        "[shell.launcher.panels]\nignored = [\"test\"]\n"
        "[shell.launcher.providers.emoji]\nprefix = \"e\"\n"
        "[lockscreen]\nmonitors = [\"DP-1\"]\n"
        "[shell.privacy]\nmic_filter_regex = \"foo\"\n"
        "[shell]\nreadline_shortcuts = true\nshow_location = false\n"
        "[shell.keyboard_layout.custom_labels]\nus = \"EN\"\n"
        "[shell.screenshot]\nconfirm_region = true\nquality = 75\n"
        "[shell.window_switcher]\nshow_caption = false\n"
        "[keybinds]\nvalidate = [\"Return\"]\n"
        "[system.monitor]\nenabled = false\ncpu_poll_seconds = 5.0\n"
        "[weather]\neffects = false\nrefresh_minutes = 60\n"
        "[calendar]\nrefresh_minutes = 30\nevent_time_format = \"%I:%M\"\n"
        "[calendar.reminders]\nuse_event_reminders = false\nall_day_digest_time = \"08:00\"\n"
        "[control_center.calendar]\nhide_past_events = true\npast_events_threshold_minutes = 10\n"
        "[audio]\nenable_power_sounds = false\nsound_theme = \"ocean\"\n"
        "[shell.session]\nshow_shortcuts = false\n"
        "[idle]\npre_action_fade_seconds = 5.0\n"
        "[notification]\nshow_actions = false\n"
        "[osd]\norientation = \"vertical\"\nposition = \"top_left\"\nhide_delay_ms = 2000\nmonitors = [\"DP-1\"]\n"
        "[osd.kinds]\nvolume = false\ncustom = false\npower_profile = false\nkeyboard_backlight = false\n"
        "[location]\nlatitude = 1.0\nlongitude = 2.0\n"
    );
    retiredRest["system"]["monitor"].as_table()->insert_or_assign("cpu_usage_activity_threshold", 40.0);
    retiredRest["shell"]["launcher"].as_table()->insert_or_assign("gif_api_key", "key");
    retiredRest["calendar"].as_table()->insert_or_assign("dedupe_ignore_patterns", toml::array{"x"});
    retiredRest["lockscreen"].as_table()->insert_or_assign("transition_duration", 900);
    retiredRest["lockscreen"].as_table()->insert_or_assign("edge_smoothness", 0.5);
    (void)andromeda::config::applyPendingConfigMigrations(retiredRest, kNoBase, 24, diag);
    expect(!diag.hasErrors(), "retired rest keys migration produced an error");
    expect(!retiredRest["wallpaper"]["transition_duration"], "wallpaper.transition_duration not erased");
    expect(!retiredRest["wallpaper"]["automation"]["recursive"], "wallpaper.automation.recursive not erased");
    expect(!retiredRest["shell"]["launcher"]["show_navigation_labels"], "launcher.show_navigation_labels not erased");
    expect(!retiredRest["shell"]["launcher"]["providers"]["emoji"]["prefix"], "providers.emoji.prefix not erased");
    expect(!retiredRest["shell"]["launcher"]["panels"]["ignored"], "launcher.panels.ignored not erased");
    expect(!retiredRest["lockscreen"]["monitors"], "lockscreen.monitors not erased");
    expect(!retiredRest["shell"]["privacy"]["mic_filter_regex"], "privacy.mic_filter_regex not erased");
    expect(!retiredRest["shell"]["readline_shortcuts"], "shell.readline_shortcuts not erased");
    expect(!retiredRest["shell"]["screenshot"]["quality"], "screenshot.quality not erased");
    expect(!retiredRest["shell"]["window_switcher"]["show_caption"], "window_switcher.show_caption not erased");
    expect(!retiredRest["keybinds"]["validate"], "keybinds.validate not erased");
    expect(!retiredRest["system"]["monitor"]["cpu_poll_seconds"], "system.monitor.cpu_poll_seconds not erased");
    expect(!retiredRest["weather"]["effects"], "weather.effects not erased");
    expect(!retiredRest["calendar"]["reminders"]["all_day_digest_time"], "all_day_digest_time not erased");
    expect(!retiredRest["control_center"]["calendar"]["hide_past_events"], "hide_past_events not erased");
    expect(!retiredRest["audio"]["sound_theme"], "audio.sound_theme not erased");
    expect(!retiredRest["shell"]["session"]["show_shortcuts"], "shell.session.show_shortcuts not erased");
    expect(!retiredRest["idle"]["pre_action_fade_seconds"], "idle.pre_action_fade_seconds not erased");
    expect(!retiredRest["notification"]["show_actions"], "notification.show_actions not erased");
    expect(!retiredRest["osd"]["hide_delay_ms"], "osd.hide_delay_ms not erased");
    expect(!retiredRest["osd"]["position"], "osd.position not erased");
    expect(!retiredRest["osd"]["kinds"], "osd.kinds not erased");
    expect(!retiredRest["system"]["monitor"]["cpu_usage_activity_threshold"], "activity threshold not erased");
    expect(!retiredRest["shell"]["launcher"]["gif_api_key"], "launcher.gif_api_key not erased");
    expect(!retiredRest["location"]["latitude"], "location.latitude not erased");
    expect(!retiredRest["location"]["longitude"], "location.longitude not erased");
    expect(!retiredRest["calendar"]["dedupe_ignore_patterns"], "dedupe_ignore_patterns not erased");
    expect(!retiredRest["lockscreen"]["transition_duration"], "lockscreen.transition_duration not erased");
    expect(!retiredRest["lockscreen"]["edge_smoothness"], "lockscreen.edge_smoothness not erased");
    expect(andromeda::config::isRetiredConfigPath("shell.launcher.show_navigation_labels"), "missed launcher retired path");
    expect(andromeda::config::isRetiredConfigPath("osd.kinds.volume"), "missed osd.kinds.volume retired path");
    expect(andromeda::config::isRetiredConfigPath("keybinds.validate"), "missed keybinds.validate retired path");
  }

} // namespace

TEST_MAIN(config_migration) {
  checkChromeHideMigration();
  checkPluginSourcesMigration();
  checkDockPlaceMigration();
  checkStatsMigration();
  checkKeyboardButtonMigration();
  checkPlainMenuBarMigration();
  checkLockEyeMigration();
  checkLockedScreenOffMigration();
  checkKeyboardOpenMigration();
  checkKeyboardLookMigration();
  checkHiddenCenterWidgetsMigration();
  checkRetiredLookKeysMigration();
  checkDefaultIslandEndLane();
  checkPreviousDefaultEndLaneUpgrades();
  checkCustomEndLaneUntouched();
  checkAccentSourceMigration();
  checkTaskbarCombineMigration();
  checkLockscreenThemeMigration();
  checkPinnedSettingsKeepsItsPin();
  checkDesktopLayoutBarsMigration();
  checkLivePlacesMigration();
  checkToolsGroupMigration();
  checkStepsThatMoved();
  checkVersionGating();
  checkReminderFingerprint();
  checkRegistryOrdering();
  checkLargeCurrentRegistrySkipsBodies();

  if (g_failures == 0) {
    std::println("config_migration_test: all checks passed");
  }
  return g_failures == 0 ? 0 : 1;
}
