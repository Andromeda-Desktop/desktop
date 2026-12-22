#include "settings.h"
#include "i18n/i18n.h"
#include "ui/themes/theme_package.h"

#define TOML_HEADER_ONLY 1
#define TOML_EXCEPTIONS 0
#include "protocols/toml.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace editor {

  namespace {

    template <typename E, std::size_t N> using Names = std::array<std::pair<E, std::string_view>, N>;

    constexpr Names<LineSpacing, 3> kSpacings{
        {{LineSpacing::Compact, "compact"}, {LineSpacing::Normal, "normal"}, {LineSpacing::Roomy, "roomy"}}};
    constexpr Names<IndentStyle, 2> kStyles{{{IndentStyle::Spaces, "spaces"}, {IndentStyle::Tabs, "tabs"}}};
    constexpr Names<ShowWhitespace, 3> kWhitespaces{
        {{ShowWhitespace::None, "none"}, {ShowWhitespace::Trailing, "trailing"}, {ShowWhitespace::All, "all"}}};
    constexpr Names<LineEnding, 2> kEndings{{{LineEnding::Lf, "lf"}, {LineEnding::Crlf, "crlf"}}};

    template <typename E, std::size_t N> std::string_view nameOf(const Names<E, N>& names, E value) {
      for (const auto& [e, name] : names) {
        if (e == value) {
          return name;
        }
      }
      return names[0].second;
    }

    template <typename E, std::size_t N> std::string choiceList(const Names<E, N>& names) {
      std::string list;
      for (const auto& entry : names) {
        list += (list.empty() ? "\"" : ", \"") + std::string(entry.second) + "\"";
      }
      return list;
    }

    std::string chordSpec(const KeyChord& chord) {
      std::string spec = keyChordToString(chord);
      std::ranges::transform(spec, spec.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
      return spec;
    }

    struct Reader {
      const toml::table& root;
      std::optional<SettingsError> error;

      const toml::node* find(std::string_view table, std::string_view key) {
        const toml::node* t = root.get(table);
        if (t == nullptr) {
          return nullptr;
        }
        if (!t->is_table()) {
          fail(*t, i18n::tr("editor.settings-error.table", "name", table));
          return nullptr;
        }
        return t->as_table()->get(key);
      }

      void fail(const toml::node& node, std::string message) {
        if (!error) {
          error = SettingsError{std::move(message), static_cast<int>(node.source().begin.line)};
        }
      }

      static std::string where(std::string_view table, std::string_view key) {
        return std::string(table) + "." + std::string(key);
      }

      void boolean(std::string_view table, std::string_view key, bool& out) {
        if (const toml::node* n = find(table, key)) {
          if (const auto v = n->value_exact<bool>()) {
            out = *v;
          } else {
            fail(*n, i18n::tr("editor.settings-error.boolean", "key", where(table, key)));
          }
        }
      }

      void integer(std::string_view table, std::string_view key, int min, int max, int& out) {
        if (const toml::node* n = find(table, key)) {
          if (const auto v = n->value_exact<std::int64_t>()) {
            out = static_cast<int>(std::clamp<std::int64_t>(*v, min, max));
          } else {
            fail(*n, i18n::tr("editor.settings-error.number", "key", where(table, key)));
          }
        }
      }

      void string(std::string_view table, std::string_view key, std::string& out) {
        if (const toml::node* n = find(table, key)) {
          if (const auto v = n->value_exact<std::string>()) {
            out = *v;
          } else {
            fail(*n, i18n::tr("editor.settings-error.text", "key", where(table, key)));
          }
        }
      }

      void themeId(std::string_view table, std::string_view key, std::string& out) {
        if (const toml::node* n = find(table, key)) {
          if (const auto v = n->value_exact<std::string>(); v && desk::themes::isThemeId(*v)) {
            out = *v;
          } else {
            fail(*n, i18n::tr("editor.settings-error.theme", "key", where(table, key)));
          }
        }
      }

      template <typename E, std::size_t N>
      bool word(const toml::node& n, std::string_view what, const Names<E, N>& names, E& out) {
        if (const auto v = n.value_exact<std::string>()) {
          for (const auto& [e, name] : names) {
            if (name == *v) {
              out = e;
              return true;
            }
          }
        }
        fail(n, i18n::tr("editor.settings-error.choice", "key", what, "choices", choiceList(names)));
        return false;
      }

      template <typename E, std::size_t N>
      void choice(std::string_view table, std::string_view key, const Names<E, N>& names, E& out) {
        if (const toml::node* n = find(table, key)) {
          word(*n, where(table, key), names, out);
        }
      }
    };

    void languages(Reader& r, std::map<std::string, IndentRule>& out) {
      const toml::node* indent = r.root.get("indent");
      const toml::node* t = indent != nullptr && indent->is_table() ? indent->as_table()->get("languages") : nullptr;
      if (t == nullptr) {
        return;
      }
      if (!t->is_table()) {
        r.fail(*t, i18n::tr("editor.settings-error.table", "name", "indent.languages"));
        return;
      }
      out.clear();
      for (const auto& [key, node] : *t->as_table()) {
        const std::string name(key.str());
        const std::string where = "indent.languages." + name;
        const toml::table* entry = node.as_table();
        if (entry == nullptr) {
          r.fail(node, i18n::tr("editor.settings-error.language", "key", where));
          return;
        }
        const toml::node* style = entry->get("style");
        const toml::node* width = entry->get("width");
        if (style == nullptr || width == nullptr) {
          r.fail(node, i18n::tr("editor.settings-error.language-parts", "key", where));
          return;
        }
        IndentRule rule;
        if (!r.word(*style, where + ".style", kStyles, rule.style)) {
          return;
        }
        const auto w = width->value_exact<std::int64_t>();
        if (!w) {
          r.fail(*width, i18n::tr("editor.settings-error.number", "key", where + ".width"));
          return;
        }
        rule.width = static_cast<int>(std::clamp<std::int64_t>(*w, SettingsLimits::kIndentWidthMin, SettingsLimits::kIndentWidthMax));
        out[name] = rule;
      }
    }

    void keys(Reader& r, std::map<std::string, std::optional<KeyChord>>& out) {
      const toml::node* t = r.root.get("keys");
      if (t == nullptr) {
        return;
      }
      if (!t->is_table()) {
        r.fail(*t, i18n::tr("editor.settings-error.table", "name", "keys"));
        return;
      }
      for (const auto& [key, node] : *t->as_table()) {
        const std::string where = "keys." + std::string(key.str());
        const auto spec = node.value_exact<std::string>();
        if (!spec) {
          r.fail(node, i18n::tr("editor.settings-error.key", "key", where));
          return;
        }
        if (spec->empty()) {
          out[std::string(key.str())] = std::nullopt;
          continue;
        }
        std::optional<KeyChord> chord;
        try {
          chord = parseKeyChordSpec(*spec);
        } catch (const std::runtime_error&) {
        }
        if (!chord) {
          r.fail(node, i18n::tr("editor.settings-error.chord", "key", where));
          return;
        }
        out[std::string(key.str())] = *chord;
      }
    }

    toml::table& tableIn(toml::table& parent, std::string_view name) {
      toml::node* t = parent.get(name);
      if (t == nullptr || !t->is_table()) {
        parent.insert_or_assign(name, toml::table{});
        t = parent.get(name);
      }
      return *t->as_table();
    }

  } // namespace

  std::map<std::string, IndentRule> defaultLanguageIndents() {
    return {{"Go", {IndentStyle::Tabs, 4}},
            {"Makefile", {IndentStyle::Tabs, 8}},
            {"Python", {IndentStyle::Spaces, 4}},
            {"YAML", {IndentStyle::Spaces, 2}}};
  }

  std::variant<EditorSettings, SettingsError> parseSettings(std::string_view text) {
    toml::parse_result parsed = toml::parse(text);
    if (!parsed) {
      const toml::parse_error& e = parsed.error();
      return SettingsError{std::string(e.description()), static_cast<int>(e.source().begin.line)};
    }
    EditorSettings s;
    Reader r{parsed.table(), std::nullopt};
    r.themeId("appearance", "scheme", s.scheme);
    r.string("appearance", "font", s.font);
    r.integer("appearance", "size", SettingsLimits::kFontSizeMin, SettingsLimits::kFontSizeMax, s.size);
    r.choice("appearance", "line_spacing", kSpacings, s.lineSpacing);
    r.boolean("appearance", "ligatures", s.ligatures);
    r.boolean("appearance", "markdown_interface_font", s.markdownInterfaceFont);
    r.choice("indent", "style", kStyles, s.indentStyle);
    r.integer("indent", "width", SettingsLimits::kIndentWidthMin, SettingsLimits::kIndentWidthMax, s.indentWidth);
    r.boolean("indent", "match_file", s.matchFile);
    r.boolean("indent", "editorconfig", s.editorconfig);
    languages(r, s.languages);
    r.boolean("editing", "indent_new_lines", s.indentNewLines);
    r.boolean("editing", "close_pairs", s.closePairs);
    r.boolean("editing", "trim_trailing", s.trimTrailing);
    r.boolean("editing", "final_newline", s.finalNewline);
    r.boolean("view", "line_numbers", s.lineNumbers);
    r.boolean("view", "current_line", s.currentLine);
    r.boolean("view", "matching_brackets", s.matchingBrackets);
    r.choice("view", "whitespace", kWhitespaces, s.whitespace);
    r.boolean("view", "wrap", s.wrap);
    r.boolean("view", "guide", s.guide);
    r.boolean("view", "limit_width", s.limitWidth);
    r.integer("view", "column", SettingsLimits::kColumnMin, SettingsLimits::kColumnMax, s.column);
    r.boolean("files", "reopen", s.reopen);
    r.boolean("files", "autosave", s.autosave);
    r.choice("files", "new_line_ending", kEndings, s.newLineEnding);
    keys(r, s.keys);
    if (r.error) {
      return *r.error;
    }
    return s;
  }

  std::string writeSettings(const EditorSettings& s, std::string_view previous) {
    toml::table root;
    if (toml::parse_result parsed = toml::parse(previous)) {
      root = std::move(parsed).table();
    }
    auto& appearance = tableIn(root, "appearance");
    appearance.insert_or_assign("scheme", s.scheme);
    appearance.insert_or_assign("font", s.font);
    appearance.insert_or_assign("size", s.size);
    appearance.insert_or_assign("line_spacing", std::string(nameOf(kSpacings, s.lineSpacing)));
    appearance.insert_or_assign("ligatures", s.ligatures);
    appearance.insert_or_assign("markdown_interface_font", s.markdownInterfaceFont);
    auto& indent = tableIn(root, "indent");
    indent.insert_or_assign("style", std::string(nameOf(kStyles, s.indentStyle)));
    indent.insert_or_assign("width", s.indentWidth);
    indent.insert_or_assign("match_file", s.matchFile);
    indent.insert_or_assign("editorconfig", s.editorconfig);
    auto& langs = tableIn(indent, "languages");
    std::vector<std::string> stale;
    for (const auto& [key, node] : langs) {
      if (!s.languages.contains(std::string(key.str()))) {
        stale.emplace_back(key.str());
      }
    }
    for (const std::string& name : stale) {
      langs.erase(name);
    }
    for (const auto& [name, rule] : s.languages) {
      toml::table entry;
      entry.insert_or_assign("style", std::string(nameOf(kStyles, rule.style)));
      entry.insert_or_assign("width", rule.width);
      entry.is_inline(true);
      langs.insert_or_assign(name, std::move(entry));
    }
    auto& editing = tableIn(root, "editing");
    editing.insert_or_assign("indent_new_lines", s.indentNewLines);
    editing.insert_or_assign("close_pairs", s.closePairs);
    editing.insert_or_assign("trim_trailing", s.trimTrailing);
    editing.insert_or_assign("final_newline", s.finalNewline);
    auto& view = tableIn(root, "view");
    view.insert_or_assign("line_numbers", s.lineNumbers);
    view.insert_or_assign("current_line", s.currentLine);
    view.insert_or_assign("matching_brackets", s.matchingBrackets);
    view.insert_or_assign("whitespace", std::string(nameOf(kWhitespaces, s.whitespace)));
    view.insert_or_assign("wrap", s.wrap);
    view.insert_or_assign("guide", s.guide);
    view.insert_or_assign("limit_width", s.limitWidth);
    view.insert_or_assign("column", s.column);
    auto& files = tableIn(root, "files");
    files.insert_or_assign("reopen", s.reopen);
    files.insert_or_assign("autosave", s.autosave);
    files.insert_or_assign("new_line_ending", std::string(nameOf(kEndings, s.newLineEnding)));
    // Only user overrides are written: a later default change still reaches the user.
    auto& keyTable = tableIn(root, "keys");
    std::vector<std::string> unbound;
    for (const auto& [key, node] : keyTable) {
      if (!s.keys.contains(std::string(key.str()))) {
        unbound.emplace_back(key.str());
      }
    }
    for (const std::string& id : unbound) {
      keyTable.erase(id);
    }
    for (const auto& [id, chord] : s.keys) {
      keyTable.insert_or_assign(id, chord ? chordSpec(*chord) : std::string());
    }
    if (keyTable.empty()) {
      root.erase("keys");
    }
    std::ostringstream out;
    out << "# Andromeda Text Editor preferences. Preferences (Ctrl+,) edits this file; hand edits apply at once.\n"
        << root << '\n';
    return out.str();
  }

} // namespace editor
