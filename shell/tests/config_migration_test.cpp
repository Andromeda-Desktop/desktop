#include "config/config_migrations.h"
#include "config/config_service.h"
#include "protocols/toml.h"
#include "wayland/wayland_connection.h"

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

  void countSyntheticMigration(toml::table&, const toml::table&, noctalia::config::schema::Diagnostics&) {
    ++g_syntheticMigrationApplications;
  }

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "config_migration_test: FAIL: {}", message);
      ++g_failures;
    }
  }

  bool hasIssuePath(const noctalia::config::LegacyConfigIssues& issues, std::string_view path) {
    return std::ranges::any_of(issues, [path](const auto& issue) { return issue.path == path; });
  }

  void checkLockscreenThemeMigration() {
    // style maps to theme: classic -> andromeda, ryoku -> ryoku; the old key goes.
    toml::table classic = toml::parse("[lockscreen]\nstyle = \"classic\"\n");
    noctalia::config::LegacyConfigIssues issues;
    noctalia::config::normalizeLegacyConfig(classic, issues);
    expect(classic["lockscreen"]["theme"].value<std::string>() == "andromeda", "classic did not become andromeda");
    expect(!classic["lockscreen"]["style"], "style was kept next to theme");
    expect(hasIssuePath(issues, "lockscreen.style"), "style migration raised no issue");

    // The merged config never invents a theme: an unset key keeps the Andromeda default.
    toml::table unset = toml::parse("[bar.main]\nradius = 12\n");
    noctalia::config::LegacyConfigIssues unsetIssues;
    noctalia::config::normalizeLegacyConfig(unset, unsetIssues);
    expect(!unset["lockscreen"], "normalization invented a lockscreen theme");
    expect(unsetIssues.empty(), "an unset theme raised an issue");

    // An explicit theme wins over a leftover style.
    toml::table both = toml::parse("[lockscreen]\ntheme = \"andromeda\"\nstyle = \"ryoku\"\n");
    noctalia::config::LegacyConfigIssues bothIssues;
    noctalia::config::normalizeLegacyConfig(both, bothIssues);
    expect(both["lockscreen"]["theme"].value<std::string>() == "andromeda", "style overrode an explicit theme");

    // The Settings overrides file migrates without inventing a theme.
    toml::table sidecar = toml::parse("[lockscreen]\nstyle = \"classic\"\n");
    noctalia::config::schema::Diagnostics diag;
    (void)noctalia::config::applyPendingConfigMigrations(sidecar, kNoBase, 16, diag);
    expect(sidecar["lockscreen"]["theme"].value<std::string>() == "andromeda", "sidecar style was not migrated");
    // An overrides file from an older install (it records config_version) keeps the Ryoku look it had.
    toml::table oldSidecar = toml::parse("config_version = 16\n[dock]\nradius = 8\n");
    (void)noctalia::config::applyPendingConfigMigrations(oldSidecar, kNoBase, 16, diag);
    expect(oldSidecar["lockscreen"]["theme"].value<std::string>() == "ryoku", "an older install lost the Ryoku look");
    // A fresh overrides file (no version yet, all migrations run) keeps the Andromeda default.
    toml::table freshSidecar = toml::parse("[dock]\nradius = 8\n");
    (void)noctalia::config::applyPendingConfigMigrations(freshSidecar, kNoBase, 0, diag);
    expect(!freshSidecar["lockscreen"], "a fresh install was moved to Ryoku");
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
    noctalia::config::schema::Diagnostics diag;
    (void)noctalia::config::applyPendingConfigMigrations(saved, kNoBase, 23, diag);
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
    expect(widget["notifications"]["capsule_padding"].value<int>() == 12, "the taskbar bell kept its narrow cell");
    expect(widget["launcher_button"]["cell_size"].value<int>() == 16, "the menu bar search kept its wide cell");
    expect(widget["control_center_button"]["cell_size"].value<int>() == 32, "a user's cell size changed");
    expect(number("edited", "capsule_radius") == 6.0 && number("edited", "padding") == 4.0, "a user's value changed");
    expect(number("other", "capsule_radius") == 8.0, "a bar outside these layouts changed");
  }

  void checkPinnedSettingsKeepsItsPin() {
    toml::table pinned = toml::parse(
        "[dock]\npinned = [\"foot\", \"dev.noctalia.Noctalia\"]\n[widget.apps]\npinned = [\"dev.noctalia.Noctalia\"]\n"
    );
    noctalia::config::LegacyConfigIssues issues;
    noctalia::config::normalizeLegacyConfig(pinned, issues);
    expect(pinned["dock"]["pinned"][1].value<std::string>() == "dev.andromeda.Settings", "the dock lost Settings");
    expect(pinned["dock"]["pinned"][0].value<std::string>() == "foot", "another dock pin changed");
    expect(
        pinned["widget"]["apps"]["pinned"][0].value<std::string>() == "dev.andromeda.Settings", "a widget lost Settings"
    );
  }

  void checkVersionGating() {
    toml::table legacy = toml::parse("[lockscreen]\nstyle = \"classic\"\n");
    noctalia::config::schema::Diagnostics diag;
    const auto stored = noctalia::config::storedConfigVersion(legacy, diag);
    expect(stored == 0, "missing config_version was not treated as legacy version 0");
    const int applied = noctalia::config::applyPendingConfigMigrations(legacy, kNoBase, stored.value_or(0), diag);
    expect(applied == noctalia::config::currentConfigVersion(), "pending migration did not reach current version");
    expect(legacy["lockscreen"]["theme"].value<std::string>() == "andromeda", "sidecar migration did not run");

    toml::table current = toml::parse(std::format(
        "config_version = {}\n[lockscreen]\nstyle = \"classic\"\n", noctalia::config::currentConfigVersion()
    ));
    noctalia::config::schema::Diagnostics currentDiag;
    const auto currentStored = noctalia::config::storedConfigVersion(current, currentDiag);
    expect(currentStored == noctalia::config::currentConfigVersion(), "current config_version was not read");
    (void)noctalia::config::applyPendingConfigMigrations(current, kNoBase, currentStored.value_or(0), currentDiag);
    expect(!current["lockscreen"]["theme"], "current sidecar replayed a historical migration");

    toml::table invalid = toml::parse("config_version = \"one\"");
    noctalia::config::schema::Diagnostics invalidDiag;
    expect(
        !noctalia::config::storedConfigVersion(invalid, invalidDiag).has_value(), "invalid config_version was accepted"
    );
    expect(invalidDiag.hasErrors(), "invalid config_version did not produce an error");
    expect(invalidDiag.hasFatalErrors(), "invalid config_version was not document-fatal");

    toml::table future = toml::parse("config_version = 999");
    noctalia::config::schema::Diagnostics futureDiag;
    expect(
        !noctalia::config::storedConfigVersion(future, futureDiag).has_value(), "future config_version was accepted"
    );
    expect(futureDiag.hasErrors(), "future config_version did not produce an error");
    expect(futureDiag.hasFatalErrors(), "future config_version was not document-fatal");

    noctalia::config::schema::Diagnostics baseline;
    baseline.componentError("widget.clock.timezone", "widget.clock", "unknown timezone", "clock.timezone.unknown");
    noctalia::config::schema::Diagnostics candidate = baseline;
    candidate.error("accessibility.ui_scale", "expected a number", "config.type.number");
    const auto introduced = candidate.introducedErrorsComparedTo(baseline);
    expect(introduced.entries.size() == 1, "diagnostic comparison did not isolate the new error");
    expect(
        introduced.entries.front().path == "accessibility.ui_scale", "diagnostic comparison returned the wrong error"
    );
  }

  void checkReminderFingerprint() {
    const noctalia::config::LegacyConfigIssues first = {{1, "bar.main", "message"}};
    const noctalia::config::LegacyConfigIssues reordered = {
        {1, "bar.second", "message"},
        {1, "bar.main", "different display message"},
    };
    const noctalia::config::LegacyConfigIssues sameReordered = {
        {1, "bar.main", "message"},
        {1, "bar.second", "message"},
    };

    const std::string firstFingerprint = noctalia::config::legacyConfigIssueFingerprint(first);
    const std::string expandedFingerprint = noctalia::config::legacyConfigIssueFingerprint(reordered);
    expect(
        expandedFingerprint == noctalia::config::legacyConfigIssueFingerprint(sameReordered),
        "fingerprint depends on issue ordering or display message"
    );
    expect(
        noctalia::config::legacyConfigFingerprintHasNewIssues(expandedFingerprint, firstFingerprint),
        "new issue was not detected"
    );
    expect(
        !noctalia::config::legacyConfigFingerprintHasNewIssues(firstFingerprint, expandedFingerprint),
        "removing an issue was treated as introducing one"
    );

    constexpr std::int64_t kStart = 1'000'000;
    expect(
        !noctalia::config::legacyConfigReminderIntervalElapsed(
            kStart + noctalia::config::kLegacyConfigReminderIntervalSeconds - 1, kStart
        ),
        "reminder became due before three days"
    );
    expect(
        noctalia::config::legacyConfigReminderIntervalElapsed(
            kStart + noctalia::config::kLegacyConfigReminderIntervalSeconds, kStart
        ),
        "reminder was not due at three days"
    );
    expect(
        noctalia::config::legacyConfigReminderIntervalElapsed(kStart - 1, kStart),
        "backward clock change did not make the reminder due"
    );
  }

  void checkRegistryOrdering() {
    int previousVersion = 0;
    for (const auto& migration : noctalia::config::configMigrations()) {
      expect(migration.toVersion > previousVersion, "migration registry is out of order");
      expect(!migration.summary.empty(), "migration registry entry has no summary");
      expect(migration.apply != nullptr, "migration registry entry has no apply function");
      previousVersion = migration.toVersion;
    }
    expect(
        previousVersion == noctalia::config::currentConfigVersion(),
        "current config version does not match the registry"
    );
    // Stored files record version 17; a lower current version would reject them as "newer than supported".
    expect(noctalia::config::currentConfigVersion() >= 17, "current config version fell below stored files");
  }

  void checkLargeCurrentRegistrySkipsBodies() {
    std::vector<noctalia::config::ConfigMigration> migrations;
    migrations.reserve(100);
    for (int version = 1; version <= 100; ++version) {
      migrations.push_back({
          .toVersion = version,
          .summary = "synthetic migration",
          .apply = countSyntheticMigration,
      });
    }

    toml::table root;
    noctalia::config::schema::Diagnostics diag;
    g_syntheticMigrationApplications = 0;
    const int current = noctalia::config::applyPendingConfigMigrations(root, kNoBase, 100, diag, migrations);
    expect(current == 100, "synthetic current version changed");
    expect(g_syntheticMigrationApplications == 0, "current sidecar executed historical migration bodies");

    const int upgraded = noctalia::config::applyPendingConfigMigrations(root, kNoBase, 99, diag, migrations);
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
    noctalia::config::schema::Diagnostics diag;
    const int applied = noctalia::config::applyPendingConfigMigrations(root, kNoBase, 17, diag);
    expect(applied == noctalia::config::currentConfigVersion(), "combine migration did not reach current version");
    expect(root["widget"]["on"]["combine_apps"].value<std::string>() == "always", "true did not become always");
    expect(root["widget"]["off"]["combine_apps"].value<std::string>() == "never", "false did not become never");
    expect(root["widget"]["enum"]["combine_apps"].value<std::string>() == "when_full", "an enum value was rewritten");
    expect(!root["widget"]["other"]["combine_apps"], "a widget without the key gained one");
  }

  void checkAccentSourceMigration() {
    toml::table root = toml::parse("config_version = 19\n[theme]\naccent_source = \"color\"\n");
    noctalia::config::schema::Diagnostics diag;
    (void)noctalia::config::applyPendingConfigMigrations(root, kNoBase, 19, diag);
    expect(root["theme"]["accent_source"].value<std::string>() == "theme", "accent_source color did not become theme");
    toml::table wallpaper = toml::parse("config_version = 19\n[theme]\naccent_source = \"wallpaper\"\n");
    (void)noctalia::config::applyPendingConfigMigrations(wallpaper, kNoBase, 19, diag);
    expect(wallpaper["theme"]["accent_source"].value<std::string>() == "wallpaper", "accent_source wallpaper was rewritten");
    toml::table handWritten = toml::parse("[theme]\naccent_source = \"color\"\n");
    noctalia::config::LegacyConfigIssues issues;
    noctalia::config::normalizeLegacyConfig(handWritten, issues);
    expect(handWritten["theme"]["accent_source"].value<std::string>() == "theme", "config.toml color did not become theme");
    expect(hasIssuePath(issues, "theme.accent_source"), "config.toml color gave no reminder");
  }

  void checkHiddenCenterWidgetsMigration() {
    toml::table root = toml::parse(
        "config_version = 21\n"
        "[bar.islands]\ncenter = [\"windows_clock\"]\nend = [\"tray\"]\n"
        "[bar.islands.monitor.\"DP-2\"]\ncenter = [\"clock\"]\n"
        "[bar.full]\nislands = false\ncenter = [\"clock\"]\n"
    );
    noctalia::config::schema::Diagnostics diag;
    (void)noctalia::config::applyPendingConfigMigrations(root, kNoBase, 21, diag);
    expect(!root["bar"]["islands"]["center"], "a hidden center lane on an islands bar was kept");
    expect(!root["bar"]["islands"]["monitor"]["DP-2"]["center"], "a hidden monitor center lane was kept");
    expect(root["bar"]["islands"]["end"].as_array() != nullptr, "the end lane was removed with the center lane");
    expect(root["bar"]["full"]["center"].as_array() != nullptr, "a visible center lane on a full bar was removed");

    // config.toml makes the bar a full bar: its center lane showed, and stays.
    toml::table fullInBase = toml::parse("config_version = 21\n[bar.main]\ncenter = [\"clock\"]\n");
    const toml::table base = toml::parse("[bar.main]\nislands = false\n");
    (void)noctalia::config::applyPendingConfigMigrations(fullInBase, base, 21, diag);
    expect(fullInBase["bar"]["main"]["center"].as_array() != nullptr, "a full bar from config.toml lost its center lane");

    // The overrides file wins over config.toml: an islands bar there loses its center lane.
    toml::table islandsOverBase = toml::parse("config_version = 21\n[bar.main]\nislands = true\ncenter = [\"clock\"]\n");
    (void)noctalia::config::applyPendingConfigMigrations(islandsOverBase, base, 21, diag);
    expect(!islandsOverBase["bar"]["main"]["center"], "islands = true in the overrides file kept a hidden center lane");

    // A new overrides file has no config_version yet: its center widgets were added on a build that shows them.
    toml::table fresh = toml::parse("[bar.islands]\ncenter = [\"windows_clock\"]\n");
    (void)noctalia::config::applyPendingConfigMigrations(fresh, kNoBase, 0, diag);
    expect(fresh["bar"]["islands"]["center"].as_array() != nullptr, "a new file lost its center widgets");

    // A file already at the current version is left alone.
    toml::table current = toml::parse(
        std::format("config_version = {}\n[bar.islands]\ncenter = [\"clock\"]\n", noctalia::config::currentConfigVersion())
    );
    (void)noctalia::config::applyPendingConfigMigrations(current, kNoBase, noctalia::config::currentConfigVersion(), diag);
    expect(current["bar"]["islands"]["center"].as_array() != nullptr, "the migration ran again on a current file");
  }

  const std::vector<std::string> kPreviousDefaultEnd = {
      "tray", "island_network", "island_bluetooth", "island_battery", "notifications", "island_divider",
      "control_center_button"
  };
  const std::vector<std::string> kDefaultIslandEnd = {
      "tray",          "island_break", "island_network", "island_bluetooth", "island_volume",
      "island_battery", "notifications", "island_divider", "control_center_button"
  };

  BarConfig resolveBar(const BarConfig& base) {
    const WaylandOutput output;
    return ConfigService::resolveForOutput(base, output, 1.0F);
  }

  void checkDefaultIslandEndLane() {
    const BarConfig resolved = resolveBar(BarConfig{});
    expect(resolved.islands, "the default bar is not an islands bar");
    expect(resolved.endWidgets == kDefaultIslandEnd, "the default end lane is not the tray island plus volume lane");
    const std::vector<std::string> start = {"launcher_button", "island_app", "island_divider", "island_workspaces"};
    expect(resolved.startWidgets == start, "the default start lane changed");
  }

  void checkPreviousDefaultEndLaneUpgrades() {
    BarConfig saved;
    saved.endWidgets = kPreviousDefaultEnd;
    expect(
        resolveBar(saved).endWidgets == kDefaultIslandEnd, "a saved previous-default end lane was not upgraded"
    );

    BarConfig customStart;
    customStart.startWidgets = {"clock"};
    customStart.endWidgets = kPreviousDefaultEnd;
    const BarConfig resolved = resolveBar(customStart);
    expect(resolved.endWidgets == kDefaultIslandEnd, "the upgrade skipped a bar with a custom start lane");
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
    flat.endWidgets = kPreviousDefaultEnd;
    expect(resolveBar(flat).endWidgets == kPreviousDefaultEnd, "a non-islands bar end lane was upgraded");
  }

} // namespace

int main() {
  checkHiddenCenterWidgetsMigration();
  checkDefaultIslandEndLane();
  checkPreviousDefaultEndLaneUpgrades();
  checkCustomEndLaneUntouched();
  checkAccentSourceMigration();
  checkTaskbarCombineMigration();
  checkLockscreenThemeMigration();
  checkPinnedSettingsKeepsItsPin();
  checkDesktopLayoutBarsMigration();
  checkVersionGating();
  checkReminderFingerprint();
  checkRegistryOrdering();
  checkLargeCurrentRegistrySkipsBodies();

  if (g_failures == 0) {
    std::println("config_migration_test: all checks passed");
  }
  return g_failures == 0 ? 0 : 1;
}
