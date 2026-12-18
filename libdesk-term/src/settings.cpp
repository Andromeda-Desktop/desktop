#include "settings.h"

#include "ui/themes/theme_package.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
// Only this file includes toml++: header-only, parse errors come back as values.
#define TOML_HEADER_ONLY 1
#define TOML_EXCEPTIONS 0
#include "protocols/toml.h"
#pragma GCC diagnostic pop

#include <algorithm>
#include <array>
#include <cctype>
#include <optional>
#include <sstream>
#include <utility>
#include <vector>

namespace term {

  namespace {

    template <typename E, std::size_t N> using Names = std::array<std::pair<E, std::string_view>, N>;

    constexpr Names<CursorShape, 3> kCursors{
        {{CursorShape::Block, "block"}, {CursorShape::Bar, "bar"}, {CursorShape::Underline, "underline"}}};
    constexpr Names<StartDir, 2> kStartDirs{{{StartDir::Home, "home"}, {StartDir::Current, "current"}}};
    constexpr Names<Bell, 3> kBells{{{Bell::Flash, "flash"}, {Bell::Sound, "sound"}, {Bell::Off, "off"}}};
    constexpr Names<Scrollback, 2> kScrollbacks{{{Scrollback::Limited, "limited"}, {Scrollback::Unlimited, "unlimited"}}};
    constexpr Names<WindowMaterial, 4> kMaterials{
        {{WindowMaterial::Solid, "solid"}, {WindowMaterial::Glass, "glass"}, {WindowMaterial::GlassSidebar, "glass_sidebar"},
         {WindowMaterial::GlassContent, "glass_content"}}};

    template <typename E, std::size_t N> std::string_view nameOf(const Names<E, N>& names, E value) {
      for (const auto& [e, name] : names) {
        if (e == value) {
          return name;
        }
      }
      return names[0].second;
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
          fail(*t, "[" + std::string(table) + "] must be a table");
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
            fail(*n, where(table, key) + " must be true or false");
          }
        }
      }

      void integer(std::string_view table, std::string_view key, int min, int max, int& out) {
        if (const toml::node* n = find(table, key)) {
          const auto v = n->value_exact<std::int64_t>();
          if (v && *v >= min && *v <= max) {
            out = static_cast<int>(*v);
          } else {
            fail(*n, where(table, key) + " must be a whole number from " + std::to_string(min) + " to "
                         + std::to_string(max));
          }
        }
      }

      void string(std::string_view table, std::string_view key, std::string& out) {
        if (const toml::node* n = find(table, key)) {
          if (const auto v = n->value_exact<std::string>()) {
            out = *v;
          } else {
            fail(*n, where(table, key) + " must be a string");
          }
        }
      }

      void themeId(std::string_view table, std::string_view key, std::string& out) {
        if (const toml::node* n = find(table, key)) {
          if (const auto v = n->value_exact<std::string>(); v && desk::themes::isThemeId(*v)) {
            out = *v;
          } else {
            fail(*n, where(table, key) + " must be \"system\", \"light\", \"dark\", \"amoled\" or a theme folder name");
          }
        }
      }

      template <typename E, std::size_t N>
      void choice(std::string_view table, std::string_view key, const Names<E, N>& names, E& out) {
        if (const toml::node* n = find(table, key)) {
          if (const auto v = n->value_exact<std::string>()) {
            for (const auto& [e, name] : names) {
              if (name == *v) {
                out = e;
                return;
              }
            }
          }
          std::string list;
          for (const auto& [e, name] : names) {
            list += (list.empty() ? "\"" : ", \"") + std::string(name) + "\"";
          }
          fail(*n, where(table, key) + " must be one of " + list);
        }
      }
    };

    void keybindings(Reader& r, Keybindings& out) {
      const toml::node* t = r.root.get("keybindings");
      if (t == nullptr) {
        return;
      }
      if (!t->is_table()) {
        r.fail(*t, "[keybindings] must be a table");
        return;
      }
      for (const auto& [key, node] : *t->as_table()) {
        const auto action = actionNamed(key.str());
        if (!action) {
          r.fail(node, "keybindings." + std::string(key.str()) + " is not an action");
          return;
        }
        const std::string where = "keybindings." + std::string(key.str());
        std::vector<const toml::node*> specs;
        if (const toml::array* list = node.as_array()) {
          for (const toml::node& item : *list) {
            specs.push_back(&item);
          }
        } else {
          specs.push_back(&node);
        }
        std::vector<Chord> chords;
        for (const toml::node* spec : specs) {
          const auto text = spec->value_exact<std::string>();
          if (text && *text == "none" && specs.size() == 1) {
            break;
          }
          const auto chord = text ? parseChord(*text) : std::nullopt;
          if (!chord) {
            r.fail(*spec, where + " must be a key like \"ctrl+shift+t\" (ctrl, shift, alt), a list of keys, or \"none\"");
            return;
          }
          chords.push_back(*chord);
        }
        out.bind(*action, std::move(chords));
      }
    }

    toml::table& tableIn(toml::table& root, std::string_view name) {
      toml::node* t = root.get(name);
      if (t == nullptr || !t->is_table()) {
        root.insert_or_assign(name, toml::table{});
        t = root.get(name);
      }
      return *t->as_table();
    }

  } // namespace

  std::variant<Settings, SettingsError> parseSettings(std::string_view text) {
    toml::parse_result parsed = toml::parse(text);
    if (!parsed) {
      const toml::parse_error& e = parsed.error();
      return SettingsError{std::string(e.description()), static_cast<int>(e.source().begin.line)};
    }
    Settings s;
    Reader r{parsed.table(), std::nullopt};
    r.themeId("appearance", "theme", s.theme);
    r.choice("appearance", "cursor", kCursors, s.cursor);
    r.boolean("appearance", "cursor_blink", s.cursorBlink);
    r.boolean("appearance", "bold_is_bright", s.boldIsBright);
    r.integer("appearance", "padding", SettingsLimits::kPaddingMin, SettingsLimits::kPaddingMax, s.padding);
    r.choice("appearance", "window", kMaterials, s.material);
    r.boolean("appearance", "floating_sidebar", s.floatingSidebar);
    r.boolean("appearance", "focus_ring", s.focusRing);
    r.string("text", "font", s.font);
    r.integer("text", "size", SettingsLimits::kFontSizeMin, SettingsLimits::kFontSizeMax, s.fontSize);
    r.choice("terminal", "scrollback", kScrollbacks, s.scrollback);
    r.integer("terminal", "scrollback_mb", SettingsLimits::kScrollbackMin, SettingsLimits::kScrollbackMax,
              s.scrollbackMb);
    r.boolean("terminal", "copy_on_select", s.copyOnSelect);
    r.boolean("terminal", "focus_follows_mouse", s.focusFollowsMouse);
    r.string("terminal", "word_separators", s.wordSeparators);
    r.integer("terminal", "scroll_rows", SettingsLimits::kScrollRowsMin, SettingsLimits::kScrollRowsMax,
              s.scrollRows);
    r.choice("terminal", "bell", kBells, s.bell);
    r.string("sessions", "shell", s.shell);
    r.choice("sessions", "start_in", kStartDirs, s.startDir);
    r.boolean("sessions", "restore", s.restoreSessions);
    r.boolean("notifications", "long_command", s.notifyLong);
    r.integer("notifications", "long_command_seconds", SettingsLimits::kNotifyMin, SettingsLimits::kNotifyMax,
              s.notifySeconds);
    r.boolean("notifications", "unfocused_only", s.notifyUnfocusedOnly);
    keybindings(r, s.keys);
    if (r.error) {
      return *r.error;
    }
    return s;
  }

  std::string writeSettings(const Settings& s, std::string_view previous) {
    toml::table root;
    if (toml::parse_result parsed = toml::parse(previous)) {
      root = std::move(parsed).table();
    }
    auto& appearance = tableIn(root, "appearance");
    appearance.insert_or_assign("theme", s.theme);
    appearance.insert_or_assign("cursor", std::string(nameOf(kCursors, s.cursor)));
    appearance.insert_or_assign("cursor_blink", s.cursorBlink);
    appearance.insert_or_assign("bold_is_bright", s.boldIsBright);
    appearance.insert_or_assign("padding", s.padding);
    appearance.insert_or_assign("window", std::string(nameOf(kMaterials, s.material)));
    appearance.erase("glass_opacity"); // an old per-app override; the desktop glass sliders drive the terminal
    appearance.insert_or_assign("floating_sidebar", s.floatingSidebar);
    appearance.insert_or_assign("focus_ring", s.focusRing);
    auto& text = tableIn(root, "text");
    text.insert_or_assign("font", s.font);
    text.insert_or_assign("size", s.fontSize);
    auto& terminal = tableIn(root, "terminal");
    terminal.insert_or_assign("scrollback", std::string(nameOf(kScrollbacks, s.scrollback)));
    terminal.insert_or_assign("scrollback_mb", s.scrollbackMb);
    terminal.insert_or_assign("copy_on_select", s.copyOnSelect);
    terminal.insert_or_assign("focus_follows_mouse", s.focusFollowsMouse);
    terminal.insert_or_assign("word_separators", s.wordSeparators);
    terminal.insert_or_assign("scroll_rows", s.scrollRows);
    terminal.insert_or_assign("bell", std::string(nameOf(kBells, s.bell)));
    auto& sessions = tableIn(root, "sessions");
    sessions.insert_or_assign("shell", s.shell);
    sessions.insert_or_assign("start_in", std::string(nameOf(kStartDirs, s.startDir)));
    sessions.insert_or_assign("restore", s.restoreSessions);
    auto& notifications = tableIn(root, "notifications");
    notifications.insert_or_assign("long_command", s.notifyLong);
    notifications.insert_or_assign("long_command_seconds", s.notifySeconds);
    notifications.insert_or_assign("unfocused_only", s.notifyUnfocusedOnly);
    // Only shortcuts that differ from the defaults: a later default change still reaches the user.
    const Keybindings defaults;
    auto& keys = tableIn(root, "keybindings");
    for (const ActionInfo& info : actionTable()) {
      const std::vector<Chord>& chords = s.keys.chords(info.action);
      if (chords == defaults.chords(info.action)) {
        keys.erase(info.name);
      } else if (chords.empty()) {
        keys.insert_or_assign(info.name, "none");
      } else if (chords.size() == 1) {
        keys.insert_or_assign(info.name, chordSpec(chords.front()));
      } else {
        toml::array list;
        for (const Chord& chord : chords) {
          list.push_back(chordSpec(chord));
        }
        keys.insert_or_assign(info.name, std::move(list));
      }
    }
    if (keys.empty()) {
      root.erase("keybindings");
    }
    std::ostringstream out;
    out << "# Andromeda Terminal preferences. Preferences (Ctrl+,) edits this file; hand edits apply at once.\n"
        << root << '\n';
    return out.str();
  }

} // namespace term
