#pragma once

#include "app/settings_file.h"
#include "core/input/key_chord.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <variant>

// What the user chose in Settings, from $XDG_CONFIG_HOME/andromeda/files.toml. The defaults are the built-in behaviour.
// Files and its picker service share the file.
struct FilesSettings {
  enum class Start : std::uint8_t { Last, Home, Folder };
  enum class TabBar : std::uint8_t { Always, Two }; // Two: only from the second tab on
  enum class NewTab : std::uint8_t { Next, End };
  enum class Typing : std::uint8_t { Jump, Search };

  // [open]
  bool singleClick = false;
  Start start = Start::Last;
  std::string startFolder; // absolute; used with Start::Folder
  bool restoreTabs = true;
  // [tabs]
  TabBar tabBar = TabBar::Always;
  NewTab newTab = NewTab::Next;
  bool fullPath = false; // the path starts at "/" inside the home folder too
  // [view]; the view new folders open with is "Use as Defaults" (view_store)
  bool foldersFirst = true;
  bool folderSizes = true; // the list's Size column counts folders in the background
  Typing typing = Typing::Jump;
  bool gitMarks = false;     // rows in a git repository show what changed
  bool details = true;       // the details pane of a browser window
  bool pickerDetails = true; // the same in a file picker
  // [ask]
  bool askTrash = false;
  bool askDelete = true;
  // [sidebar]: ids of the built-in rows and groups that do not show (files_settings::kSidebarRows)
  std::set<std::string> hidden;
  // [keys]: command id -> chord; nullopt (written as "") unbinds the command's default shortcut.
  std::map<std::string, std::optional<KeyChord>> keys;

  bool operator==(const FilesSettings&) const = default;
};

using FilesSettingsFile = SettingsFile<FilesSettings>;

namespace files_settings {
  // The sidebar rows Settings can hide: FileBrowser::Place ids, the user folders by art name, and the Tags group.
  inline constexpr std::string_view kSidebarRows[] = {"recents", "starred",  "home",   "desktop", "documents", "downloads", "pictures",
                                                      "music",   "videos",   "this-pc", "network", "tags",      "trash"};

  // A wrong type, an unknown word or a bad chord is an error with its line; unknown keys are left alone.
  [[nodiscard]] std::variant<FilesSettings, SettingsFileError> parse(std::string_view text);
  // The TOML for `settings`. Keys and tables of `previous` that this version does not know stay.
  [[nodiscard]] std::string write(const FilesSettings& settings, std::string_view previous);
  // Moves the choices that state.json held into the file. Files and the picker service each have their own state.json,
  // so whichever writes the file reads the other's too; each removes only its own keys.
  void adoptState(FilesSettingsFile& file, StateStore& state, const std::filesystem::path& otherState, bool picker);
} // namespace files_settings
