#pragma once

#include "app/command_table.h"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace editor {

  // Every command the editor adds, with the chords it ships.
  inline constexpr auto kEditorShortcuts = [] {
    constexpr auto ctrl = KeyMod::Ctrl, shift = KeyMod::Shift, alt = KeyMod::Alt;
    return std::to_array<BuiltinShortcut>({
        {"window.close", std::nullopt},
        {"app.preferences", KeyChord{XKB_KEY_comma, ctrl}},
        {"view.zoom-in", KeyChord{XKB_KEY_plus, ctrl}, KeyChord{XKB_KEY_equal, ctrl}},
        {"view.zoom-out", KeyChord{XKB_KEY_minus, ctrl}},
        {"view.zoom-reset", KeyChord{XKB_KEY_0, ctrl}},
        {"file.new", KeyChord{XKB_KEY_n, ctrl}},
        {"file.open", KeyChord{XKB_KEY_o, ctrl}},
        {"file.project", std::nullopt},
        {"file.save", KeyChord{XKB_KEY_s, ctrl}},
        {"file.save-as", KeyChord{XKB_KEY_s, ctrl | shift}},
        {"file.close", KeyChord{XKB_KEY_w, ctrl}},
        {"view.toggle-sidebar", KeyChord{XKB_KEY_F9, 0}},
        {"view.next", KeyChord{XKB_KEY_Tab, ctrl}},
        {"view.previous", KeyChord{XKB_KEY_Tab, ctrl | shift}},
        {"view.split", std::nullopt},
        {"view.preview", std::nullopt},
        {"edit.undo", KeyChord{XKB_KEY_z, ctrl}},
        {"edit.redo", KeyChord{XKB_KEY_z, ctrl | shift}},
        {"edit.find", KeyChord{XKB_KEY_f, ctrl}},
        {"edit.find-next", KeyChord{XKB_KEY_F3, 0}},
        {"edit.find-previous", KeyChord{XKB_KEY_F3, shift}},
        {"edit.replace", KeyChord{XKB_KEY_h, ctrl}},
        {"edit.next-occurrence", KeyChord{XKB_KEY_d, ctrl}},
        {"edit.comment", KeyChord{XKB_KEY_slash, ctrl}},
        {"edit.up", KeyChord{XKB_KEY_Up, alt}},
        {"edit.down", KeyChord{XKB_KEY_Down, alt}},
        {"edit.duplicate", KeyChord{XKB_KEY_d, ctrl | shift}},
        {"edit.delete-lines", KeyChord{XKB_KEY_k, ctrl | shift}},
        {"edit.join", KeyChord{XKB_KEY_j, ctrl}},
        {"edit.indent", KeyChord{XKB_KEY_bracketright, ctrl}},
        {"edit.outdent", KeyChord{XKB_KEY_bracketleft, ctrl}},
        {"edit.sort", std::nullopt},
        {"go.line", KeyChord{XKB_KEY_g, ctrl}},
        {"go.quick", KeyChord{XKB_KEY_p, ctrl}},
        {"go.commands", KeyChord{XKB_KEY_p, ctrl | shift}},
        {"view.metadata", std::nullopt},
        {"view.shortcuts", std::nullopt},
        {"view.dismiss", KeyChord{XKB_KEY_Escape, 0}},
    });
  }();

  // The id of a command the editor adds: a build error unless kEditorShortcuts names it.
  struct EditorCommandId {
    consteval EditorCommandId(const char* name) : id(name) {
      if (!std::ranges::contains(kEditorShortcuts, std::string_view(name), &BuiltinShortcut::id)) {
        throw "add the command to kEditorShortcuts";
      }
    }
    const char* id;
  };

  // Every command the editor's table holds, the standard ones included.
  [[nodiscard]] std::span<const BuiltinShortcut> builtinShortcuts();

  // The [keys] entries that differ from the built-in chord; one equal to it keeps the command as built, alternate included.
  [[nodiscard]] std::map<std::string, std::optional<KeyChord>>
  changedShortcuts(const std::map<std::string, std::optional<KeyChord>>& keys);

} // namespace editor
