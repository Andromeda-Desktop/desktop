#pragma once

#include "config/config.h"
#include "protocols/async_file_writer.h"
#include "protocols/toml.h"

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace andromeda {

  // The settings a desktop shell may change at runtime, named by their dotted config keys ("input.touchpad.tap",
  // "appearance.border_width"). Values cross the protocol as plain text: "true", "0.3", "25", "adaptive", "us,de".
  // An empty value means unset, which restores the value from config.toml or the built-in default.

  [[nodiscard]] std::span<const std::string_view> managedSettingKeys();
  // "workspace.<N>.layout.mode" (N from 1) is also settable: it writes a [[workspace]] index = N rule with that
  // layout mode to the settings file; an empty value removes the rule. workspaceLayoutIndex returns N for such a key.
  [[nodiscard]] std::optional<int64_t> workspaceLayoutIndex(std::string_view key);
  [[nodiscard]] std::string workspaceLayoutKey(int64_t index);
  // The rules those keys wrote in a settings document: index to mode.
  [[nodiscard]] std::vector<std::pair<int64_t, std::string>> documentWorkspaceLayouts(std::string_view document);

  // Effective value of `key` in `config` as protocol text; empty when unset or when `key` is not a managed setting.
  [[nodiscard]] std::string managedSettingValue(const Config& config, std::string_view key);

  // A validated value ready to store, or std::monostate to remove the key.
  using ManagedSettingValue = std::variant<std::monostate, bool, int64_t, double, std::string>;

  struct ManagedSettingParse {
    std::optional<ManagedSettingValue> value;
    std::string error; // set when value is empty
  };

  // Validates `text` against `key`'s type and range.
  [[nodiscard]] ManagedSettingParse parseManagedSetting(std::string_view key, std::string_view text);

  // The file Andromeda writes these settings to: next to `configRoot`, or in the user's config dir when `configRoot`
  // is a system default. It is loaded after config.toml and its includes.
  [[nodiscard]] std::filesystem::path managedSettingsFile(const std::filesystem::path& configRoot);

  // True for a file in a config dir Andromeda or the system ships, which holds no choice of the user's.
  [[nodiscard]] bool shippedConfigFile(const std::filesystem::path& file);

  // Sets or removes `key` in the generated settings `file`. `running` is the config in effect: a write of a glass slider
  // saves what it shows for the sliders that replace the file's old glass keys.
  void saveManagedSetting(
      const std::filesystem::path& file, std::string_view key, const ManagedSettingValue& value, const Config& running,
      WriteDone done = {}
  );

  // Sets or removes every key, in order, in one rewrite of `file`.
  void saveManagedSettings(
      const std::filesystem::path& file, const std::vector<std::pair<std::string, ManagedSettingValue>>& values,
      const Config& running, WriteDone done = {}
  );

  // Same edit on a TOML document, for tests.
  [[nodiscard]] std::string editManagedSetting(
      std::string_view existing, std::string_view key, const ManagedSettingValue& value, const Config& running
  );

  // Binds `chord` to `action` in the settings file's [keybinds], or removes the entry when `action` is empty so
  // config.toml or the built-in set applies again. kUnboundAction ("none") unbinds the chord.
  void saveManagedKeybind(
      const std::filesystem::path& file, std::string_view chord, std::string_view action, WriteDone done = {}
  );

  // Sets [global_shortcuts."<app>"] <id> in the settings file; an empty chord turns the shortcut off.
  void saveManagedGlobalShortcut(
      const std::filesystem::path& file, std::string_view app, std::string_view id, std::string_view chord,
      WriteDone done = {}
  );

  // The [keybinds] entries of a settings document as written, chord text to action text; table-form entries report
  // their `action`.
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> documentKeybinds(std::string_view document);

  // Per-app CPU rules from Settings: a [[window_rule]] in the settings `file` with only match.app_id = "^<id>$" and
  // `qos`. `qos` "normal" removes the app's rule.
  void saveManagedAppQos(
      const std::filesystem::path& file, std::string_view appId, std::string_view qos, WriteDone done = {}
  );
  // The app rules saveManagedAppQos wrote in a settings document: app id to qos text.
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> documentAppQos(std::string_view document);

  // One app's window rule from Settings: `settings` (windowRuleToml) replaces the [[window_rule]] this wrote for the app
  // before; an empty table removes it. Every other rule in `file` stays.
  void saveManagedWindowRule(
      const std::filesystem::path& file, std::string_view appId, const toml::table& settings, WriteDone done = {}
  );

  // Volatile keys ("power.on_battery"): settable like any managed setting, kept in memory only, absent from
  // managedSettingKeys() and the settings file. An empty value (monostate) restores the default.
  [[nodiscard]] std::span<const std::string_view> volatileSettingKeys();
  [[nodiscard]] bool isVolatileSetting(std::string_view key);
  // A mirror of a shell key: only the shell's runtime layer writes it (AR6).
  [[nodiscard]] bool isShellMirrorSetting(std::string_view key);
  void setVolatileSetting(std::string_view key, const ManagedSettingValue& value);

  // Layer values that sit above the settings file, as TOML merged over it on every config load. Never persisted.
  void setManagedRuntimeOverlay(std::span<const std::pair<std::string, ManagedSettingValue>> values);
  [[nodiscard]] const std::string& managedRuntimeOverlay();

  // Replaces the removed glass keys of `root`'s [appearance] with the sliders that look the same; a slider the table
  // already sets wins. Drops the removed blur keys, which have no replacement.
  void convertOldGlass(toml::table& root);

  // True when the TOML document `root` sets `key`.
  [[nodiscard]] bool documentSetsKey(std::string_view root, std::string_view key);
  // documentSetsKey for many keys with one parse.
  [[nodiscard]] std::vector<bool> documentSetsKeys(std::string_view root, std::span<const std::string_view> keys);

} // namespace andromeda
