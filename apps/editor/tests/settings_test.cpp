#include "settings.h"
#include "shortcuts.h"

#include "core/input/key_modifiers.h"
#include "protocols/settings_defaults_check.h"
#include "protocols/settings_scopes_check.h"

#include <cstdio>
#include <xkbcommon/xkbcommon-keysyms.h>

using namespace editor;

namespace {
  int failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  }

  EditorSettings parsed(std::string_view text, const char* what) {
    const auto result = parseSettings(text);
    if (const auto* error = std::get_if<SettingsError>(&result)) {
      std::fprintf(stderr, "FAIL: %s: %s (line %d)\n", what, error->message.c_str(), error->line);
      ++failures;
      return {};
    }
    return std::get<EditorSettings>(result);
  }

  std::optional<SettingsError> failure(std::string_view text) {
    const auto result = parseSettings(text);
    if (const auto* error = std::get_if<SettingsError>(&result)) {
      return *error;
    }
    return std::nullopt;
  }

  bool contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

  EditorSettings everythingChanged() {
    EditorSettings s;
    s.scheme = "solarized-dark";
    s.font = "JetBrains Mono";
    s.size = 17;
    s.lineSpacing = LineSpacing::Roomy;
    s.ligatures = true;
    s.markdownInterfaceFont = false;
    s.indentStyle = IndentStyle::Tabs;
    s.indentWidth = 3;
    s.matchFile = false;
    s.editorconfig = false;
    s.languages = {{"Rust", {IndentStyle::Spaces, 4}}, {"Go", {IndentStyle::Spaces, 2}}};
    s.indentNewLines = false;
    s.closePairs = false;
    s.trimTrailing = true;
    s.finalNewline = false;
    s.lineNumbers = false;
    s.currentLine = false;
    s.matchingBrackets = false;
    s.whitespace = ShowWhitespace::Trailing;
    s.wrap = false;
    s.guide = true;
    s.limitWidth = true;
    s.column = 120;
    s.reopen = false;
    s.autosave = true;
    s.newLineEnding = LineEnding::Crlf;
    s.keys = {{"edit.find", KeyChord{XKB_KEY_f, KeyMod::Ctrl | KeyMod::Shift}},
              {"file.save", std::nullopt},
              {"view.zoom-in", KeyChord{XKB_KEY_plus, KeyMod::Ctrl}},
              {"file.open", KeyChord{XKB_KEY_Return, KeyMod::Alt}}};
    return s;
  }
} // namespace

int main(int argc, char** argv) {
  const EditorSettings defaults;
  const std::string scopes = settings_scopes::problems(argc > 1 ? argv[1] : "", "editor", writeSettings(defaults, ""));
  expect(scopes.empty(), scopes.c_str());
  // The installed file also lists every command's built-in chord, or none, which loads as no change at all.
  EditorSettings listed;
  for (const BuiltinShortcut& builtin : builtinShortcuts()) {
    listed.keys.emplace(builtin.id, builtin.shortcut);
  }
  const std::string installed = settings_defaults::problems(
      argc > 2 ? argv[2] : "", writeSettings(listed, ""),
      +[](std::string_view text) {
        auto result = parseSettings(text);
        if (auto* settings = std::get_if<EditorSettings>(&result)) {
          settings->keys = changedShortcuts(settings->keys);
        }
        return result;
      });
  expect(installed.empty(), installed.c_str());
  const EditorSettings fromEmpty = parsed("", "empty text");
  expect(fromEmpty == defaults, "empty text gives the defaults");
  expect(defaults.scheme == "system" && defaults.size == 13 && defaults.indentWidth == 4 && defaults.column == 100
             && defaults.wrap && !defaults.autosave && defaults.newLineEnding == LineEnding::Lf,
         "default values");
  expect(parsed(writeSettings(defaults, ""), "written defaults") == defaults, "written defaults parse back");

  const EditorSettings changed = everythingChanged();
  expect(changed != defaults, "the changed settings differ in every field");
  expect(parsed(writeSettings(changed, ""), "round trip") == changed, "every key round-trips");
  expect(parsed(writeSettings(changed, writeSettings(defaults, "")), "round trip over previous") == changed,
         "a write over an earlier file round-trips");

  const std::string written = writeSettings(defaults, "");
  for (std::string_view key :
       {"scheme", "font", "size", "line_spacing", "ligatures", "markdown_interface_font", "style", "width", "match_file",
        "editorconfig", "indent_new_lines", "close_pairs", "trim_trailing", "final_newline", "line_numbers",
        "current_line", "matching_brackets", "whitespace", "wrap", "guide", "limit_width", "column", "reopen",
        "autosave", "new_line_ending"}) {
    expect(contains(written, std::string(key) + " = "), "the writer emits every known key");
  }

  const std::string kept = writeSettings(changed,
                                         "# my notes\n[appearance]\nfuture_option = 7\n\n[experiments]\nflag = true\n"
                                         "[indent.languages]\nZig = { style = \"tabs\", width = 2 }\n");
  expect(contains(kept, "future_option = 7"), "an unknown key survives a write");
  expect(contains(kept, "[experiments]") && contains(kept, "flag = true"), "an unknown table survives a write");
  expect(parsed(kept, "kept").scheme == "solarized-dark", "known keys are rewritten next to unknown ones");
  expect(parsed(kept, "kept").languages.count("Zig") == 0, "a language the settings no longer hold is removed");

  const EditorSettings clamped = parsed("[appearance]\nsize = 99\n[indent]\nwidth = 0\n[view]\ncolumn = 5\n"
                                        "[indent.languages]\nGo = { style = \"tabs\", width = 40 }\n",
                                        "clamped");
  expect(clamped.size == SettingsLimits::kFontSizeMax, "size above the limit clamps");
  expect(clamped.indentWidth == SettingsLimits::kIndentWidthMin, "width below the limit clamps");
  expect(clamped.column == SettingsLimits::kColumnMin, "column below the limit clamps");
  expect(clamped.languages.at("Go").width == SettingsLimits::kIndentWidthMax, "a language width clamps");
  expect(parsed("[appearance]\nsize = 1\n", "small").size == SettingsLimits::kFontSizeMin, "size below the limit clamps");
  expect(parsed("[view]\ncolumn = 4000\n", "wide").column == SettingsLimits::kColumnMax, "column above the limit clamps");

  const auto badWord = failure("[appearance]\nsize = 12\n\n[view]\nwhitespace = \"everything\"\n");
  expect(badWord && badWord->line == 5, "a bad enum word is an error with its line");
  const auto badSpacing = failure("[appearance]\nline_spacing = \"tight\"\n");
  expect(badSpacing && badSpacing->line == 2, "a bad line spacing is an error with its line");
  const auto badType = failure("[view]\nwrap = \"yes\"\n");
  expect(badType && badType->line == 2, "a wrong type is an error with its line");
  const auto badNumber = failure("[appearance]\nsize = \"big\"\n");
  expect(badNumber && badNumber->line == 2, "a number given as text is an error");
  const auto badToml = failure("[view\nwrap = true\n");
  expect(badToml && badToml->line == 1, "broken TOML is an error with its line");
  const auto badLanguage = failure("[indent.languages]\nGo = { style = \"tabs\", width = 4 }\nPython = { style = \"mixed\", width = 4 }\n");
  expect(badLanguage && badLanguage->line == 3, "a bad language style is an error with its line");
  const auto badChord = failure("[keys]\n\"edit.find\" = \"ctrl+nokey\"\n");
  expect(badChord && badChord->line == 2, "an unknown key name is an error with its line");
  expect(failure("[keys]\n\"edit.find\" = \"super+f\"\n").has_value(), "a Super chord is an error");
  expect(failure("[keys]\n\"edit.find\" = 3\n").has_value(), "a chord that is not text is an error");

  expect(defaults.languages == defaultLanguageIndents(), "the defaults hold the language rules");
  expect(defaults.languages.size() == 4 && defaults.languages.at("Go") == IndentRule{IndentStyle::Tabs, 4}
             && defaults.languages.at("Makefile") == IndentRule{IndentStyle::Tabs, 8}
             && defaults.languages.at("Python") == IndentRule{IndentStyle::Spaces, 4}
             && defaults.languages.at("YAML") == IndentRule{IndentStyle::Spaces, 2},
         "an absent [indent.languages] gives Go, Makefile, Python and YAML");
  const EditorSettings withoutTable = parsed("[indent]\nwidth = 2\n", "without table");
  expect(withoutTable.languages == defaultLanguageIndents(), "an [indent] without languages keeps the defaults");
  const EditorSettings emptyTable = parsed("[indent.languages]\n", "empty table");
  expect(emptyTable.languages.empty(), "a present empty [indent.languages] holds no rules");
  const EditorSettings removedOne = parsed("[indent.languages]\nGo = { style = \"tabs\", width = 4 }\n", "one rule");
  expect(removedOne.languages.size() == 1 && removedOne.languages.contains("Go"), "a present table replaces the defaults");
  EditorSettings none;
  none.languages.clear();
  const std::string noneText = writeSettings(none, writeSettings(defaults, ""));
  expect(parsed(noneText, "no rules").languages.empty(), "an emptied rule list stays empty after a write");

  for (const KeyChord& chord : {KeyChord{XKB_KEY_f, KeyMod::Ctrl}, KeyChord{XKB_KEY_comma, KeyMod::Ctrl},
                                KeyChord{XKB_KEY_minus, KeyMod::Ctrl}, KeyChord{XKB_KEY_0, KeyMod::Ctrl},
                                KeyChord{XKB_KEY_F3, KeyMod::Shift}, KeyChord{XKB_KEY_Tab, KeyMod::Ctrl | KeyMod::Shift},
                                KeyChord{XKB_KEY_slash, KeyMod::Ctrl | KeyMod::Alt}}) {
    EditorSettings s;
    s.keys["x.cmd"] = chord;
    expect(parsed(writeSettings(s, ""), "chord").keys.at("x.cmd") == chord, "a chord survives the file");
  }
  const std::string lower = writeSettings(parsed("[keys]\n\"edit.find\" = \"Ctrl+F\"\n", "upper"), "");
  expect(contains(lower, "= 'ctrl+f'"), "a chord is written as lowercase text");
  const EditorSettings unbound = parsed("[keys]\n\"file.save\" = \"\"\n", "unbound");
  expect(unbound.keys.size() == 1 && !unbound.keys.at("file.save").has_value(), "an empty chord unbinds");
  EditorSettings reset = unbound;
  reset.keys.clear();
  expect(!contains(writeSettings(reset, writeSettings(unbound, "")), "file.save"), "a removed override leaves the file");

  return failures == 0 ? 0 : 1;
}
