#pragma once

#include <string>
#include <string_view>
#include <vector>

class ConfigService;

namespace andromeda::config {
  struct OverrideHooks;
}

// What the override store does for a bar and its monitor overrides. A mutation that has to wait for the overrides file
// runs later and reports true.

[[nodiscard]] const andromeda::config::OverrideHooks& barOverrideHooks();

[[nodiscard]] bool isOverrideOnlyBar(const ConfigService& config, std::string_view name);
[[nodiscard]] bool canMoveBarOverride(const ConfigService& config, std::string_view name, int direction);
[[nodiscard]] bool canDeleteBarOverride(const ConfigService& config, std::string_view name);
bool createBarOverride(ConfigService& config, std::string_view name);
bool moveBarOverride(ConfigService& config, std::string_view name, int direction);
// Carries shell.panel_anchor_bar to the new name in the same commit.
bool renameBarOverride(ConfigService& config, std::string_view oldName, std::string_view newName);
// Clears shell.panel_anchor_bar with the bar it names, in the same commit.
bool deleteBarOverride(ConfigService& config, std::string_view name);

[[nodiscard]] bool
isOverrideOnlyMonitorOverride(const ConfigService& config, std::string_view barName, std::string_view match);
bool createMonitorOverride(ConfigService& config, std::string_view barName, std::string_view match);
bool renameMonitorOverride(
    ConfigService& config, std::string_view barName, std::string_view oldMatch, std::string_view newMatch
);
bool deleteMonitorOverride(ConfigService& config, std::string_view barName, std::string_view match);

// Lane content as the settings GUI presents it: the widget list plus the capsule groups it
// references, so moving a widget into a lane's group still reports the lane as overridden.
[[nodiscard]] bool hasEffectiveBarLaneOverride(const ConfigService& config, const std::vector<std::string>& lanePath);
// Reverts a lane to the config file: drops the lane-list override and restores the capsule groups
// that lane references, leaving groups owned by other lanes alone.
bool resetBarLaneOverride(ConfigService& config, const std::vector<std::string>& lanePath, bool* changed = nullptr);
