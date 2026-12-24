#pragma once

#include "shell/settings/settings_registry.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class ConfigService;
class SettingsControl;

namespace settings {

  // A setting changed outside the Settings window, from one row: a switch, a level or a choice. Text, lists, colours
  // and shortcuts need the window.
  struct QuickSetting {
    enum class Kind : std::uint8_t { Switch, Level, Choice };
    Kind kind = Kind::Switch;
    bool on = false;
    double value = 0.0;
    double minValue = 0.0;
    double maxValue = 1.0;
    double step = 1.0;
    std::string text; // "48 px", or the label of the choice in use
  };

  // One change of settings, ready to commit together.
  struct SettingWrite {
    std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> values;
    std::vector<std::vector<std::string>> clears;
    std::vector<OverrideStash> stashes;
  };

  // Nothing for a row that needs the window, and for every row of the Privacy and Security and Lock Screen pages: one
  // stray Enter must not weaken them.
  [[nodiscard]] std::optional<QuickSetting> quickSetting(const SettingEntry& entry);

  // The writes the Settings window makes for the same change. `value` is 0 or 1 for a switch; a level is clamped to
  // its range and step.
  [[nodiscard]] SettingWrite quickSettingWrite(const SettingEntry& entry, double value);
  [[nodiscard]] SettingWrite quickSettingWrite(const SettingEntry& entry, std::string_view choice);
  [[nodiscard]] SettingWrite quickSettingReset(const SettingEntry& entry);

  // Makes `entry` read as if the value had landed; the compositor answers later than the row draws.
  void showQuickSetting(SettingEntry& entry, double value);
  void showQuickSetting(SettingEntry& entry, std::string_view choice);

  // Takes the compositor's part out of `write`, as (key, value) in commit order: clears, writes, then restored values,
  // which win. The caller sends it only after the rest landed in the config.
  [[nodiscard]] std::vector<std::pair<std::string, std::string>>
  takeCompositorWrites(SettingWrite& write, const ConfigService& config);

  // Sends the writes to the compositor as one change, and notes them in the config's change journal.
  void commitCompositorWrites(
      SettingsControl& compositor, ConfigService& config,
      const std::vector<std::pair<std::string, std::string>>& writes
  );

} // namespace settings
