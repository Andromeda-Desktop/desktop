#include "config/config_migrations.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <set>
#include <string>
#include <string_view>

namespace noctalia::config {
  namespace {

    // Versions 1-16 upgraded upstream Noctalia schemas and are retired; numbering continues so stored files stay valid.
    constexpr int kLockscreenThemeMigrationVersion = 17;
    // Fingerprint id for the [shell.animation] reminder; no stored-file migration carries this number.
    constexpr int kShellAnimationIssueVersion = 18;
    constexpr int kTaskbarCombineMigrationVersion = 19;
    // Fingerprint id for the kLegacyThemeKeys reminders; no stored-file migration carries this number.
    constexpr int kLegacyThemeKeyIssueVersion = 20;
    constexpr int kAccentSourceMigrationVersion = 21;
    // Fingerprint id for the [shell.screen_corners] reminder; no stored-file migration carries this number.
    constexpr int kShellScreenCornersIssueVersion = 22;
    constexpr int kHiddenCenterWidgetsMigrationVersion = 23;
    constexpr int kChromeHideMigrationVersion = 24;

    // lockscreen.style (ryoku | classic) became lockscreen.theme (ryoku | andromeda). keepRyokuWhenUnset writes ryoku
    // when neither key is set, for installs from before the theme key.
    template <typename OnChanged>
    void migrateLockscreenTheme(toml::table& root, bool keepRyokuWhenUnset, OnChanged&& onChanged) {
      auto* section = root["lockscreen"].as_table();
      const auto style = section != nullptr ? (*section)["style"].value<std::string>() : std::nullopt;
      if (section != nullptr && section->contains("theme")) {
        if (section->erase("style") > 0) {
          onChanged("lockscreen.style");
        }
        return;
      }
      if (!style.has_value() && !keepRyokuWhenUnset) {
        return;
      }
      if (section == nullptr) {
        root.insert_or_assign("lockscreen", toml::table{});
        section = root["lockscreen"].as_table();
      }
      section->insert_or_assign("theme", style.value_or("ryoku") == "classic" ? "andromeda" : "ryoku");
      if (section->erase("style") > 0) {
        onChanged("lockscreen.style");
      }
    }

    void migrateLockscreenThemeSidecar(toml::table& root, const toml::table&, schema::Diagnostics& diag) {
      // A file that records an older config_version comes from an install that had the Ryoku look; a fresh overrides
      // file has no version yet and keeps the Andromeda default.
      migrateLockscreenTheme(root, root.contains(kConfigVersionKey), [&diag](const std::string& path) {
        diag.warn(path, "lockscreen style is now theme");
      });
    }

    // taskbar combine_apps (bool) became an enum: true is "always", false is "never".
    void migrateTaskbarCombine(toml::table& root, const toml::table&, schema::Diagnostics& diag) {
      auto* widgets = root["widget"].as_table();
      if (widgets == nullptr) {
        return;
      }
      for (auto&& [name, node] : *widgets) {
        auto* widget = node.as_table();
        const auto combine = widget != nullptr ? (*widget)["combine_apps"].value<bool>() : std::nullopt;
        if (!combine.has_value()) {
          continue;
        }
        widget->insert_or_assign("combine_apps", *combine ? "always" : "never");
        diag.warn(std::format("widget.{}.combine_apps", name.str()), "combine_apps is now always, when_full or never");
      }
    }

    // theme.accent_source "color" became "theme"; a colour the compositor saved moves to "custom" on its first
    // settings batch (ConfigService::moveLegacyCompositorThemeKeys).
    constexpr std::string_view kAccentSourceMessage = "accent_source color is now theme or custom";

    template <typename OnChanged>
    void migrateAccentSource(toml::table& root, OnChanged&& onChanged) {
      auto* theme = root["theme"].as_table();
      if (theme == nullptr || (*theme)["accent_source"].value<std::string>() != "color") {
        return;
      }
      theme->insert_or_assign("accent_source", "theme");
      onChanged();
    }

    void migrateAccentSourceSidecar(toml::table& root, const toml::table&, schema::Diagnostics& diag) {
      migrateAccentSource(root, [&diag] { diag.warn("theme.accent_source", std::string(kAccentSourceMessage)); });
    }

    // Before version 23 the live activity island hid the center lane of an islands bar, so its widgets never showed.
    // They show now and take the island's rest pill: drop them so the bar keeps the look it had. A file with no
    // config_version is new, and its center widgets were added on purpose. A bar is an islands bar unless the overrides
    // file, or else the config files under it, set islands = false.
    void migrateHiddenCenterWidgets(toml::table& root, const toml::table& base, schema::Diagnostics& diag) {
      auto* bars = root["bar"].as_table();
      if (bars == nullptr || !root.contains(kConfigVersionKey)) {
        return;
      }
      for (auto&& [name, node] : *bars) {
        auto* bar = node.as_table();
        if (bar == nullptr
            || !(*bar)["islands"].value<bool>().value_or(base["bar"][name.str()]["islands"].value_or(true))) {
          continue;
        }
        if (bar->erase("center") > 0) {
          diag.warn(std::format("bar.{}.center", name.str()), "removed: an islands bar never showed these widgets");
        }
        if (auto* monitors = (*bar)["monitor"].as_table()) {
          for (auto&& [match, monitor] : *monitors) {
            if (auto* table = monitor.as_table(); table != nullptr && table->erase("center") > 0) {
              diag.warn(
                  std::format("bar.{}.monitor.{}.center", name.str(), match.str()),
                  "removed: an islands bar never showed these widgets"
              );
            }
          }
        }
      }
    }

    constexpr std::array<std::string_view, 5> kOldChromeHideKeys = {
        "auto_hide", "smart_auto_hide", "reserve_space", "auto_hide_delay_ms", "show_on_workspace_switch",
    };

    [[nodiscard]] std::optional<bool> boolValue(const toml::table* table, std::string_view key) {
      return table != nullptr ? (*table)[key].value<bool>() : std::nullopt;
    }

    template <typename OnChanged>
    void migrateChromeHideTable(
        toml::table& table, const toml::table* baseTable, const toml::table* parentTable,
        const toml::table* baseParentTable, std::string_view path, OnChanged&& onChanged
    ) {
      const bool hasHide = table.contains("hide");
      const bool hasSmart = table.contains("smart_auto_hide");
      const bool hasAuto = table.contains("auto_hide");
      const auto resolve = [&](std::string_view key) {
        if (const auto v = table[key].value<bool>()) {
          return *v;
        }
        if (const auto v = boolValue(baseTable, key)) {
          return *v;
        }
        if (const auto v = boolValue(parentTable, key)) {
          return *v;
        }
        return boolValue(baseParentTable, key).value_or(false);
      };
      bool changed = false;
      if (!hasHide && (hasSmart || hasAuto)) {
        const bool smart = resolve("smart_auto_hide");
        const bool autoHide = resolve("auto_hide");
        const std::string_view hide = smart ? "covered" : (autoHide ? "always" : "never");
        table.insert_or_assign("hide", hide);
        changed = true;
      }
      for (const std::string_view key : kOldChromeHideKeys) {
        if (table.erase(key) > 0) {
          changed = true;
        }
      }
      if (changed) {
        onChanged(std::string(path));
      }
    }

    template <typename OnChanged>
    void migrateChromeHideSection(
        toml::table& section, const toml::table* baseSection, std::string_view path, OnChanged&& onChanged
    ) {
      if (auto* monitors = section["monitor"].as_table()) {
        const toml::table* baseMonitors = baseSection != nullptr ? (*baseSection)["monitor"].as_table() : nullptr;
        for (auto&& [match, monitor] : *monitors) {
          auto* table = monitor.as_table();
          if (table == nullptr) {
            continue;
          }
          const toml::table* baseMonitor = baseMonitors != nullptr ? (*baseMonitors)[match.str()].as_table() : nullptr;
          migrateChromeHideTable(
              *table, baseMonitor, &section, baseSection, std::format("{}.monitor.{}", path, match.str()), onChanged
          );
        }
      }
      migrateChromeHideTable(section, baseSection, nullptr, nullptr, path, onChanged);
    }

    template <typename OnChanged>
    void migrateChromeHide(toml::table& root, const toml::table& base, OnChanged&& onChanged) {
      if (auto* bars = root["bar"].as_table()) {
        const toml::table* baseBars = base["bar"].as_table();
        for (auto&& [name, node] : *bars) {
          auto* bar = node.as_table();
          if (bar == nullptr) {
            continue;
          }
          const toml::table* baseBar = baseBars != nullptr ? (*baseBars)[name.str()].as_table() : nullptr;
          migrateChromeHideSection(*bar, baseBar, std::format("bar.{}", name.str()), onChanged);
        }
      }
      if (auto* dock = root["dock"].as_table()) {
        migrateChromeHideSection(*dock, base["dock"].as_table(), "dock", onChanged);
      }
    }

    constexpr std::string_view kChromeHideMessage =
        "auto_hide, smart_auto_hide, reserve_space, auto_hide_delay_ms and show_on_workspace_switch are replaced by hide = \"never\" | \"covered\" | \"always\"";

    void migrateChromeHideSidecar(toml::table& root, const toml::table& base, schema::Diagnostics& diag) {
      migrateChromeHide(root, base, [&diag](const std::string& path) {
        diag.warn(path, std::string(kChromeHideMessage));
      });
    }

    std::uint64_t stableIssueHash(int migrationVersion, std::string_view path) {
      constexpr std::uint64_t kOffset = 14695981039346656037ULL;
      constexpr std::uint64_t kPrime = 1099511628211ULL;
      std::uint64_t hash = kOffset;
      const auto append = [&hash](std::string_view value) {
        for (const unsigned char byte : value) {
          hash ^= byte;
          hash *= kPrime;
        }
      };
      append(std::to_string(migrationVersion));
      append(":");
      append(path);
      return hash;
    }

    std::set<std::string> splitFingerprint(std::string_view fingerprint) {
      std::set<std::string> entries;
      std::size_t start = 0;
      while (start < fingerprint.size()) {
        const std::size_t end = fingerprint.find(',', start);
        const std::size_t length = end == std::string_view::npos ? fingerprint.size() - start : end - start;
        if (length > 0) {
          entries.emplace(fingerprint.substr(start, length));
        }
        if (end == std::string_view::npos) {
          break;
        }
        start = end + 1;
      }
      return entries;
    }

  } // namespace

  const std::vector<ConfigMigration>& configMigrations() {
    static const std::vector<ConfigMigration> migrations = {
        {
            .toVersion = kLockscreenThemeMigrationVersion,
            .summary = "lockscreen: style (ryoku | classic) is now theme (ryoku | andromeda)",
            .apply = migrateLockscreenThemeSidecar,
        },
        {
            .toVersion = kTaskbarCombineMigrationVersion,
            .summary = "taskbar: combine_apps (true | false) is now always | when_full | never",
            .apply = migrateTaskbarCombine,
        },
        {
            .toVersion = kAccentSourceMigrationVersion,
            .summary = "theme: accent_source color is now theme or custom",
            .apply = migrateAccentSourceSidecar,
        },
        {
            .toVersion = kHiddenCenterWidgetsMigrationVersion,
            .summary = "bar: center widgets an islands bar never showed are removed",
            .apply = migrateHiddenCenterWidgets,
        },
        {
            .toVersion = kChromeHideMigrationVersion,
            .summary = "bar/dock: auto_hide, smart_auto_hide, reserve_space, auto_hide_delay_ms and show_on_workspace_switch are now hide",
            .apply = migrateChromeHideSidecar,
        },
    };
    return migrations;
  }

  int currentConfigVersion() {
    const auto& migrations = configMigrations();
    return migrations.empty() ? 0 : migrations.back().toVersion;
  }

  std::optional<int> storedConfigVersion(const toml::table& root, schema::Diagnostics& diag) {
    const toml::node* node = root.get(kConfigVersionKey);
    if (node == nullptr) {
      return 0;
    }

    const auto value = node->value<std::int64_t>();
    if (!value.has_value()) {
      diag.fatal(std::string(kConfigVersionKey), "expected a non-negative integer", "config.version.invalid");
      return std::nullopt;
    }
    if (*value < 0 || *value > std::numeric_limits<int>::max()) {
      diag.fatal(std::string(kConfigVersionKey), "expected a non-negative integer", "config.version.invalid");
      return std::nullopt;
    }

    const int version = static_cast<int>(*value);
    if (version > currentConfigVersion()) {
      diag.fatal(
          std::string(kConfigVersionKey),
          std::format("version {} is newer than supported version {}", version, currentConfigVersion()),
          "config.version.unsupported"
      );
      return std::nullopt;
    }
    return version;
  }

  int applyPendingConfigMigrations(
      toml::table& root, const toml::table& base, int storedVersion, schema::Diagnostics& diag,
      std::span<const ConfigMigration> migrations
  ) {
    int appliedVersion = storedVersion;
    for (const ConfigMigration& migration : migrations) {
      if (migration.toVersion <= storedVersion) {
        continue;
      }
      migration.apply(root, base, diag);
      appliedVersion = migration.toVersion;
    }
    return appliedVersion;
  }

  void normalizeLegacyConfig(toml::table& root, LegacyConfigIssues& issues) {
    migrateLockscreenTheme(root, false, [&issues](const std::string& path) {
      issues.push_back({
          .migrationVersion = kLockscreenThemeMigrationVersion,
          .path = path,
          .message = "lockscreen style is deprecated; use theme = \"ryoku\" or \"andromeda\"",
      });
    });
    migrateAccentSource(root, [&issues] {
      issues.push_back({
          .migrationVersion = kAccentSourceMigrationVersion,
          .path = "theme.accent_source",
          .message = std::string(kAccentSourceMessage),
      });
    });
    if (eraseLegacyShellAnimation(root)) {
      issues.push_back({
          .migrationVersion = kShellAnimationIssueVersion,
          .path = "shell.animation",
          .message = "shell.animation is ignored; set enabled and speed in the compositor's [animation] section",
      });
    }
    if (eraseLegacyShellScreenCorners(root)) {
      issues.push_back({
          .migrationVersion = kShellScreenCornersIssueVersion,
          .path = "shell.screen_corners",
          .message = "shell.screen_corners is ignored; set enabled and size in the compositor's [screen_corners] section",
      });
    }
    for (const LegacyThemeKey& legacy : eraseLegacyThemeKeys(root)) {
      issues.push_back({
          .migrationVersion = kLegacyThemeKeyIssueVersion,
          .path = std::format("{}.{}", legacy.section, legacy.key),
          .message = std::format("{}.{} is ignored; set \"{}\" in theme-overrides.toml [values] (or in Settings)",
                                 legacy.section, legacy.key, legacy.themeKey),
      });
    }
    const toml::table noBase;
    migrateChromeHide(root, noBase, [&issues](const std::string& path) {
      issues.push_back({
          .migrationVersion = kChromeHideMigrationVersion,
          .path = path,
          .message = std::string(kChromeHideMessage),
      });
    });
  }

  std::vector<std::pair<std::string, std::string>> legacyShellAnimationSettings(const toml::table& root) {
    std::vector<std::pair<std::string, std::string>> settings;
    const auto* section = root["shell"]["animation"].as_table();
    if (section == nullptr) {
      return settings;
    }
    if (const auto enabled = (*section)["enabled"].value<bool>(); enabled.has_value() && !*enabled) {
      settings.emplace_back("animation.enabled", "false");
    }
    if (const auto speed = (*section)["speed"].value<double>(); speed.has_value() && std::isfinite(*speed) && *speed != 1.0) {
      settings.emplace_back("animation.speed", std::format("{:g}", std::clamp(*speed, 0.05, 4.0)));
    }
    return settings;
  }

  bool eraseLegacyShellAnimation(toml::table& root) {
    auto* shell = root["shell"].as_table();
    return shell != nullptr && shell->erase("animation") > 0;
  }

  std::vector<std::pair<std::string, std::string>> legacyShellScreenCornersSettings(const toml::table& root) {
    std::vector<std::pair<std::string, std::string>> settings;
    const auto* section = root["shell"]["screen_corners"].as_table();
    if (section == nullptr) {
      return settings;
    }
    if (const auto enabled = (*section)["enabled"].value<bool>(); enabled.value_or(false)) {
      settings.emplace_back("screen_corners.enabled", "true");
    }
    if (const auto size = (*section)["size"].value<std::int64_t>(); size.has_value() && *size != 32) {
      settings.emplace_back("screen_corners.size", std::format("{}", std::clamp<std::int64_t>(*size, 1, 100)));
    }
    return settings;
  }

  bool eraseLegacyShellScreenCorners(toml::table& root) {
    auto* shell = root["shell"].as_table();
    return shell != nullptr && shell->erase("screen_corners") > 0;
  }

  std::vector<LegacyThemeKey> eraseLegacyThemeKeys(toml::table& root) {
    std::vector<LegacyThemeKey> erased;
    for (const LegacyThemeKey& legacy : kLegacyThemeKeys) {
      if (auto* section = root[legacy.section].as_table(); section != nullptr && section->erase(legacy.key) > 0) {
        erased.push_back(legacy);
      }
    }
    return erased;
  }

  std::string legacyConfigIssueFingerprint(const LegacyConfigIssues& issues) {
    std::set<std::string> entries;
    for (const LegacyConfigIssue& issue : issues) {
      entries.insert(std::format("{:016x}", stableIssueHash(issue.migrationVersion, issue.path)));
    }

    std::string fingerprint;
    for (const std::string& entry : entries) {
      if (!fingerprint.empty()) {
        fingerprint.push_back(',');
      }
      fingerprint += entry;
    }
    return fingerprint;
  }

  bool legacyConfigFingerprintHasNewIssues(std::string_view currentFingerprint, std::string_view previousFingerprint) {
    const std::set<std::string> current = splitFingerprint(currentFingerprint);
    const std::set<std::string> previous = splitFingerprint(previousFingerprint);
    return std::ranges::any_of(current, [&previous](const std::string& entry) { return !previous.contains(entry); });
  }

  bool legacyConfigReminderIntervalElapsed(std::int64_t nowEpochSeconds, std::int64_t previousEpochSeconds) {
    return previousEpochSeconds > nowEpochSeconds
        || nowEpochSeconds - previousEpochSeconds >= kLegacyConfigReminderIntervalSeconds;
  }

} // namespace noctalia::config
