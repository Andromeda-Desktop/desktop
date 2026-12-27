#pragma once

#include "compositors/settings_control.h"
#include "shell/settings/settings_registry.h"
#include "shell/setup/setup_client.h"
#include "shell/setup/setup_steps_model.h"
#include "ui/palette.h"
#include "widgets/placed_widgets.h"

#include <cstddef>
#include <optional>
#include <span>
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
  // In a list with no page around it, a title from Settings has its page's name in front; the bar and the dock, which
  // share their pages, give their own.
  [[nodiscard]] std::string
  listedName(const std::vector<settings::SettingEntry>& registry, std::string_view owner, std::string_view path);

  struct ChangeRow {
    std::string name;
    ValueText old;
    ValueText now;
    bool known = false; // false: listed under "Other settings"
  };

  // The changes of one part: the settings with a name first, then the others. A name that two rows share, or that says
  // nothing by itself, is listed as `listedName` gives it. `lockWidgets` are those here, for their kinds.
  [[nodiscard]] std::vector<ChangeRow> changeRows(
      Part part, const Plan& plan, const std::vector<settings::SettingEntry>& registry,
      std::span<const CompositorAction> actions = {}, std::span<const DesktopWidgetState> lockWidgets = {}
  );

  [[nodiscard]] bool isPlugin(const Command& command);
  // A command in full as it is shown: without the compositor's `spawn:`, the session hooks one command a line, and a
  // setting with the words of its options.
  [[nodiscard]] std::string commandShown(const Command& command);
  // When a command runs ("Shortcut Super+Shift+T"), the plugin's id, or the setting's name.
  [[nodiscard]] std::string
  commandTitle(const Command& command, const std::vector<settings::SettingEntry>& registry);

  [[nodiscard]] std::string partName(Part part);
  [[nodiscard]] std::string_view partGlyph(Part part);
  // What an export of this part holds ("System bar, dock, 6 widgets").
  [[nodiscard]] std::string exportValue(Part part, const ExportPreview& preview);
  // Why something is left out or was not applied.
  [[nodiscard]] std::string reasonText(std::string_view reason);
  [[nodiscard]] std::string errorText(const Error& error);
  // What an import or a restore that may have changed the desktop says about it.
  [[nodiscard]] std::string stoppedText(const Error& error);
  // "20 Dec 2026", local time.
  [[nodiscard]] std::string dayText(std::int64_t seconds);

  // Your own files: "51 files, 3.3 MB" for the list, or that nothing is added.
  [[nodiscard]] std::string ownSummary(const OwnList& list);
  [[nodiscard]] std::string ownEntryDetail(const OwnEntry& entry);
  // The rows to remove from a list that holds more than a setup carries; empty when it fits.
  [[nodiscard]] std::string ownOverLimit(const OwnList& list);
  // "2 folders, 1 file": what a setup brings.
  [[nodiscard]] std::string ownBroughtSummary(const std::vector<Command>& commands);
  // "38 files, 6 replace yours".
  [[nodiscard]] std::string ownBroughtDetail(const OwnBrings& brings);
  // "init.lua: replaces yours, 1.2 KB" for a file of the entry `entry`.
  [[nodiscard]] std::string ownFileLine(const OwnFile& file, std::string_view entry);

  struct Stays {
    std::string text;
    std::vector<std::string> lines; // empty: nothing stays
  };
  // Those of your own files that an export leaves on this computer.
  [[nodiscard]] Stays ownStays(const std::vector<LeftOut>& leftOut);

  // "Before importing NAME", or "Before restoring the setup from DAY".
  [[nodiscard]] std::string previousTitle(const Entry& entry);
  [[nodiscard]] std::string keepTitle(const Entry& entry);
  // What the keep prompt says; a timed setup counts `seconds` down and names what may need undoing.
  [[nodiscard]] std::string keepText(const Entry& entry, long seconds);

  // “a”, “b” and “c”; past ten the rest is counted.
  [[nodiscard]] std::string namesText(const std::vector<std::string>& names);

  struct StepsText {
    std::string title;
    std::string body; // may be empty
  };
  // What the steps card and its notification say. `pacman`: names to install by hand on such a system are of the AUR.
  [[nodiscard]] StepsText stepsText(const StepsModel& model, bool pacman);

} // namespace setup
