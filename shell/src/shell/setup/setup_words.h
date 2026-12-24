#pragma once

#include "shell/settings/settings_registry.h"
#include "shell/setup/setup_client.h"
#include "ui/palette.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The words the setup sheets and the keep prompt show for what the helper answered.
namespace setup {

  // Text from a setup file is data: control characters and bidi marks come out as visible escapes.
  [[nodiscard]] std::string printable(std::string_view text);
  // A command in full: each of its line breaks is marked and then broken, so that empty lines cannot hide one.
  [[nodiscard]] std::string commandText(std::string_view text);
  // A name from a setup file, at most 200 characters.
  [[nodiscard]] std::string shownName(std::string_view name);
  // The version a file was saved with, without the program name `andromeda --version` puts before it.
  [[nodiscard]] std::string versionText(std::string_view version);

  struct ValueText {
    std::string text;
    std::optional<ColorSpec> dot; // a colour shows as a dot with its name
  };

  // `entry` is the registry row of the setting, or null.
  [[nodiscard]] ValueText valueText(const settings::SettingEntry* entry, const nlohmann::json& value);

  [[nodiscard]] const settings::SettingEntry*
  findEntry(const std::vector<settings::SettingEntry>& registry, std::string_view owner, std::string_view path);

  struct SettingName {
    std::string text;
    const settings::SettingEntry* entry = nullptr; // the setting's row in Settings
    bool known = false; // false: the text is the setting's path made readable
  };

  [[nodiscard]] SettingName
  settingName(const std::vector<settings::SettingEntry>& registry, std::string_view owner, std::string_view path);
  // In a list with no page around it, a title from Settings has its page's name in front.
  [[nodiscard]] std::string
  listedName(const std::vector<settings::SettingEntry>& registry, std::string_view owner, std::string_view path);

  struct ChangeRow {
    std::string name;
    ValueText old;
    ValueText now;
    bool known = false; // false: listed under "Other settings"
  };

  // The changes of one part: the settings with a name first, then the others.
  [[nodiscard]] std::vector<ChangeRow>
  changeRows(Part part, const Plan& plan, const std::vector<settings::SettingEntry>& registry);

  [[nodiscard]] bool isPlugin(const Command& command);
  // When a command runs ("Shortcut Super+Shift+T"), the plugin's id, or the setting's name.
  [[nodiscard]] std::string
  commandTitle(const Command& command, const std::vector<settings::SettingEntry>& registry);

  [[nodiscard]] std::string partName(Part part);
  [[nodiscard]] std::string_view partGlyph(Part part);
  // What an export of this part holds ("Bar, dock, 6 widgets").
  [[nodiscard]] std::string exportValue(Part part, const ExportPreview& preview);
  // Why something is left out or was not applied.
  [[nodiscard]] std::string reasonText(std::string_view reason);
  [[nodiscard]] std::string errorText(const Error& error);
  // What an import or a restore that may have changed the desktop says about it.
  [[nodiscard]] std::string stoppedText(const Error& error);
  // "20 Dec 2026", local time.
  [[nodiscard]] std::string dayText(std::int64_t seconds);

} // namespace setup
