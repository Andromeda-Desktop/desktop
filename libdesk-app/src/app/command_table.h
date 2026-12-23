#pragma once

#include "core/input/key_chord.h"
#include "core/input/key_modifiers.h"

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

// A command's chords as the app ships them.
struct BuiltinShortcut {
  std::string_view id;
  std::optional<KeyChord> shortcut;
  std::optional<KeyChord> alternate{};
};

// The chords of the commands every app gets.
inline constexpr std::array<BuiltinShortcut, 5> kStandardShortcuts{{
    {"window.close", KeyChord{XKB_KEY_w, KeyMod::Ctrl}},
    {"window.maximize", std::nullopt},
    {"window.fullscreen", KeyChord{XKB_KEY_F11, 0}},
    {"window.minimize", KeyChord{XKB_KEY_m, KeyMod::Ctrl}},
    {"app.quit", KeyChord{XKB_KEY_q, KeyMod::Ctrl}},
}};

// The entry of `id` in `table`, or one without chords.
[[nodiscard]] constexpr BuiltinShortcut builtinShortcut(std::span<const BuiltinShortcut> table, std::string_view id) {
  for (const BuiltinShortcut& entry : table) {
    if (entry.id == id) {
      return entry;
    }
  }
  return {id, std::nullopt};
}

// One table of app commands. The window keys, the menu, the launcher's action panel and the a11y tree all read
// this table, so a command has one label, one shortcut and one enabled rule everywhere.
struct AppCommand {
  std::string id;                  // stable, dotted: "file.copy", "view.toggle-sidebar"
  std::string label;               // translated, shown in menus
  std::string group;               // menu section id: "File", "Edit", "View", "Go", "Window", or the app's own
  std::optional<KeyChord> shortcut;
  std::function<bool()> enabled;   // empty = always enabled
  std::function<void()> run;
  std::optional<KeyChord> alternate; // a second chord that runs the command; menus show only `shortcut`
};

class CommandTable {
public:
  // Replaces a command with the same id. A shortcut that another command already holds is dropped from the new
  // command (logged): the first registration owns the chord.
  void add(AppCommand command);
  void remove(std::string_view id);

  // A user's choice of shortcut for a command: nullopt unbinds it. The choice owns both slots: the command's
  // alternate chord is cleared. It survives add() of the same id, and holds for an id added later. False, and
  // nothing changes, when another command already holds the chord: the caller asks the user, then unbinds that
  // command first.
  bool setShortcut(std::string_view id, std::optional<KeyChord> chord);
  // Drops the user's choice for a command: its shortcut and alternate are the ones add() was given (each left
  // unbound when another command holds that chord now).
  void resetShortcut(std::string_view id);
  // The first command whose shortcut or alternate is exactly this chord, or nullptr.
  [[nodiscard]] const AppCommand* holder(const KeyChord& chord) const;

  [[nodiscard]] const AppCommand* find(std::string_view id) const;
  [[nodiscard]] bool isEnabled(std::string_view id) const;
  // Runs an enabled command. False when the id is unknown or the command is disabled.
  bool run(std::string_view id) const;
  // The enabled command whose shortcut or alternate matches the key, or nullptr. A chord written with a symbol
  // that needs Shift (Ctrl+plus) also matches when Shift is held to type it.
  [[nodiscard]] const AppCommand* match(std::uint32_t sym, std::uint32_t modifiers) const;
  // Matches and runs; true when a command took the key.
  bool handleKey(std::uint32_t sym, std::uint32_t modifiers) const;

  [[nodiscard]] const std::vector<AppCommand>& commands() const noexcept { return m_commands; }

  // The translated title of an app's own group; the shared groups have theirs.
  void setGroupTitle(std::string group, std::string title);
  // The title a menu shows for a group: the shared or set title, else the id.
  [[nodiscard]] std::string groupTitle(const std::string& group) const;

private:
  std::vector<AppCommand> m_commands;
  std::map<std::string, std::optional<KeyChord>, std::less<>> m_overrides; // by command id
  using Chords = std::pair<std::optional<KeyChord>, std::optional<KeyChord>>; // shortcut, alternate
  std::map<std::string, Chords, std::less<>> m_defaults; // the chords add() was given, by id
  std::vector<std::pair<std::string, std::string>> m_groupTitles;
};
