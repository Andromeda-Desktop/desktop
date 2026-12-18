#pragma once

#include "settings.h"

#include <filesystem>
#include <optional>
#include <string_view>

namespace editor {

  // The properties of the .editorconfig files that apply to one file, after `unset` and the spec's defaults:
  // indent_size = tab (or absent with indent_style = tab) takes tab_width, and tab_width defaults to a numeric
  // indent_size. end_of_line = cr is not representable and reads as unset.
  struct EditorConfig {
    std::optional<IndentStyle> style;
    std::optional<int> indentSize;
    std::optional<int> tabWidth;
    std::optional<LineEnding> ending;
    std::optional<bool> finalNewline;
    std::optional<bool> trimTrailing;
    bool operator==(const EditorConfig&) const = default;
  };

  // The properties one .editorconfig text gives to `relativePath` (relative to the file's folder, '/' separated).
  [[nodiscard]] EditorConfig parseEditorConfigFor(std::string_view fileText, std::string_view relativePath);

  // Walks from the folder of `file` up through its parents (the canonical path; stops after root = true, at "/" or after
  // 32 levels), reading each .editorconfig (first 64 KB) through a process-wide cache keyed by path, mtime and size.
  // Blocking file I/O: call it on a worker thread only. Unreadable files are skipped.
  [[nodiscard]] EditorConfig editorConfigFor(const std::filesystem::path& file);

} // namespace editor
