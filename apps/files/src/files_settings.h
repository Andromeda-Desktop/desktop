#pragma once

#include "app/settings_file.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <variant>

// The user's choices, from $XDG_CONFIG_HOME/andromeda/files.toml. Files and its picker service share the file.
struct FilesSettings {
  bool details = true;       // [view] details: the details pane of a browser window
  bool pickerDetails = true; // [view] picker_details: the same in a file picker
  bool operator==(const FilesSettings&) const = default;
};

using FilesSettingsFile = SettingsFile<FilesSettings>;

// A syntax error rejects the file; a bad value only loses its own key.
[[nodiscard]] std::variant<FilesSettings, SettingsFileError> parseFilesSettings(std::string_view text);
[[nodiscard]] std::string writeFilesSettings(const FilesSettings& settings, std::string_view previous);
// Moves the choices that state.json held into the file. Files and the picker service each have their own state.json,
// so whichever writes the file reads the other's too; each removes only its own keys.
void adoptFilesState(FilesSettingsFile& file, StateStore& state, const std::filesystem::path& otherState, bool picker);
