#pragma once

#include "config/override_value.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class ConfigService;
class SettingsControl;

namespace settings {

  // Entries for compositor settings carry {"andromeda", <config key parts>...}; they commit through the compositor's
  // settings manager instead of overrides.toml. Returns the dotted compositor key, or nothing for a shell path.
  [[nodiscard]] std::optional<std::string> compositorSettingKey(const std::vector<std::string>& path);
  // The entry path of a dotted compositor key: {"andromeda", <key parts>...}.
  [[nodiscard]] std::vector<std::string> compositorSettingPath(std::string_view key);
  // A shell override value as the compositor settings manager takes it.
  [[nodiscard]] std::string compositorSettingText(const ConfigOverrideValue& value);

  // Sends the writes to the compositor as one change, and notes them in the config's change journal.
  void commitCompositorWrites(
      SettingsControl& compositor, ConfigService& config,
      const std::vector<std::pair<std::string, std::string>>& writes
  );

} // namespace settings
