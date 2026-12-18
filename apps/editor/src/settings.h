#pragma once

#include "core/input/key_chord.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace editor {

  enum class LineSpacing : std::uint8_t { Compact, Normal, Roomy };
  enum class IndentStyle : std::uint8_t { Spaces, Tabs };
  enum class ShowWhitespace : std::uint8_t { None, Trailing, All };
  enum class LineEnding : std::uint8_t { Lf, Crlf };

  struct IndentRule {
    IndentStyle style = IndentStyle::Spaces;
    int width = 4;
    bool operator==(const IndentRule&) const = default;
  };

  struct SettingsError {
    std::string message;
    int line = 0; // 1-based; 0 when the error has no position
    bool operator==(const SettingsError&) const = default;
  };

  struct SettingsLimits {
    static constexpr int kFontSizeMin = 8, kFontSizeMax = 32;
    static constexpr int kIndentWidthMin = 1, kIndentWidthMax = 8;
    static constexpr int kColumnMin = 20, kColumnMax = 400;
  };

  // The language rules of an absent [indent.languages] table.
  [[nodiscard]] std::map<std::string, IndentRule> defaultLanguageIndents();

  // User preferences, from $XDG_CONFIG_HOME/andromeda/editor.toml. The defaults are the built-in behaviour.
  struct EditorSettings {
    // [appearance]
    std::string scheme = "system"; // a theme id
    std::string font;              // empty: the design-token mono font
    int size = 13;                 // px at ui_scale 1
    LineSpacing lineSpacing = LineSpacing::Normal;
    bool ligatures = false;
    bool markdownInterfaceFont = true;
    // [indent]
    IndentStyle indentStyle = IndentStyle::Spaces;
    int indentWidth = 4;
    bool matchFile = true;
    bool editorconfig = true;
    std::map<std::string, IndentRule> languages = defaultLanguageIndents(); // [indent.languages], by language name
    // [editing]
    bool indentNewLines = true;
    bool closePairs = true;
    bool trimTrailing = false;
    bool finalNewline = true;
    // [view]
    bool lineNumbers = true;
    bool currentLine = true;
    bool matchingBrackets = true;
    ShowWhitespace whitespace = ShowWhitespace::None;
    bool wrap = true;
    bool guide = false;
    bool limitWidth = false;
    int column = 100;
    // [files]
    bool reopen = true;
    bool autosave = false;
    LineEnding newLineEnding = LineEnding::Lf;
    // [keys]: command id -> chord; nullopt (written as "") unbinds the command's default shortcut.
    std::map<std::string, std::optional<KeyChord>> keys;

    bool operator==(const EditorSettings&) const = default;
  };

  // A number outside its limits is clamped; a wrong type, an unknown word or a bad chord is an error with its line.
  [[nodiscard]] std::variant<EditorSettings, SettingsError> parseSettings(std::string_view text);
  // The TOML for `settings`: every known key is written. Keys and tables of `previous` this version does not know stay.
  [[nodiscard]] std::string writeSettings(const EditorSettings& settings, std::string_view previous);

} // namespace editor
