#include "shortcuts.h"

#include <vector>

namespace editor {

  std::span<const BuiltinShortcut> builtinShortcuts() {
    static const std::vector<BuiltinShortcut> table = [] {
      std::vector<BuiltinShortcut> all(kEditorShortcuts.begin(), kEditorShortcuts.end());
      for (const BuiltinShortcut& standard : kStandardShortcuts) {
        if (!std::ranges::contains(kEditorShortcuts, standard.id, &BuiltinShortcut::id)) {
          all.push_back(standard);
        }
      }
      return all;
    }();
    return table;
  }

  std::map<std::string, std::optional<KeyChord>>
  changedShortcuts(const std::map<std::string, std::optional<KeyChord>>& keys) {
    std::map<std::string, std::optional<KeyChord>> changed;
    for (const auto& [command, chord] : keys) {
      if (chord != builtinShortcut(builtinShortcuts(), command).shortcut) {
        changed.emplace(command, chord);
      }
    }
    return changed;
  }

} // namespace editor
