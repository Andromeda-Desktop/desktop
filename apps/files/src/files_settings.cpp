#include "files_settings.h"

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

namespace {
  template <typename E, std::size_t N> using Names = std::array<std::pair<E, std::string_view>, N>;

  constexpr Names<bool, 2> kClicks{{{false, "double"}, {true, "single"}}};
  constexpr Names<FilesSettings::Start, 3> kStarts{
      {{FilesSettings::Start::Last, "last"}, {FilesSettings::Start::Home, "home"}, {FilesSettings::Start::Folder, "folder"}}};
  constexpr Names<FilesSettings::TabBar, 2> kTabBars{{{FilesSettings::TabBar::Always, "always"}, {FilesSettings::TabBar::Two, "two"}}};
  constexpr Names<FilesSettings::NewTab, 2> kNewTabs{{{FilesSettings::NewTab::Next, "next"}, {FilesSettings::NewTab::End, "end"}}};
  constexpr Names<FilesSettings::Typing, 2> kTypings{{{FilesSettings::Typing::Jump, "jump"}, {FilesSettings::Typing::Search, "search"}}};

  template <typename E, std::size_t N> std::string nameOf(const Names<E, N>& names, E value) {
    const auto it = std::ranges::find(names, value, &std::pair<E, std::string_view>::first);
    return std::string((it == names.end() ? names.begin() : it)->second);
  }

  std::string chordSpec(const KeyChord& chord) {
    std::string spec = keyChordToString(chord);
    std::ranges::transform(spec, spec.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return spec;
  }

  // Reads known keys; the first wrong one is the error.
  struct Reader {
    const toml::table& root;
    std::optional<FilesSettingsError> error;

    void fail(const toml::node& node, std::string message) {
      if (!error) {
        error = FilesSettingsError{std::move(message), static_cast<int>(node.source().begin.line)};
      }
    }

    const toml::table* table(std::string_view name) {
      const toml::node* node = root.get(name);
      if (node != nullptr && !node->is_table()) {
        fail(*node, "[" + std::string(name) + "] must be a table");
        return nullptr;
      }
      return node == nullptr ? nullptr : node->as_table();
    }

    const toml::node* find(std::string_view name, std::string_view key) {
      const toml::table* t = table(name);
      return t == nullptr ? nullptr : t->get(key);
    }

    static std::string where(std::string_view name, std::string_view key) { return std::string(name) + "." + std::string(key); }

    void boolean(std::string_view name, std::string_view key, bool& out) {
      if (const toml::node* node = find(name, key)) {
        if (const auto value = node->value_exact<bool>()) {
          out = *value;
        } else {
          fail(*node, where(name, key) + " must be true or false");
        }
      }
    }

    template <typename E, std::size_t N> void choice(std::string_view name, std::string_view key, const Names<E, N>& names, E& out) {
      const toml::node* node = find(name, key);
      if (node == nullptr) {
        return;
      }
      std::string list;
      const auto value = node->value_exact<std::string>();
      for (const auto& [e, word] : names) {
        if (value && *value == word) {
          out = e;
          return;
        }
        list += (list.empty() ? "\"" : ", \"") + std::string(word) + "\"";
      }
      fail(*node, where(name, key) + " must be one of " + list);
    }

    void startFolder(std::string& out) {
      if (const toml::node* node = find("open", "start_folder")) {
        const auto value = node->value_exact<std::string>();
        if (value && (value->empty() || value->starts_with('/'))) {
          out = *value;
        } else {
          fail(*node, "open.start_folder must be a full path like \"/home/me/Work\"");
        }
      }
    }

    void hidden(std::set<std::string>& out) {
      const toml::node* node = find("sidebar", "hidden");
      if (node == nullptr) {
        return;
      }
      const toml::array* list = node->as_array();
      if (list == nullptr) {
        fail(*node, "sidebar.hidden must be a list like [\"network\", \"tags\"]");
        return;
      }
      for (const toml::node& entry : *list) {
        const auto value = entry.value_exact<std::string>();
        if (!value) {
          fail(entry, "sidebar.hidden must hold names like \"network\"");
          return;
        }
        out.insert(*value);
      }
    }

    void keys(std::map<std::string, std::optional<KeyChord>>& out) {
      const toml::table* t = table("keys");
      if (t == nullptr) {
        return;
      }
      for (const auto& [key, node] : *t) {
        const std::string id(key.str());
        const auto spec = node.value_exact<std::string>();
        std::optional<KeyChord> chord;
        if (spec && !spec->empty()) {
          try {
            chord = parseKeyChordSpec(*spec);
          } catch (const std::runtime_error&) {
          }
        }
        if (!spec || (!spec->empty() && !chord)) {
          fail(node, "keys.\"" + id + "\" must be a key like \"ctrl+shift+f\" (ctrl, shift, alt), or \"\" to remove the shortcut");
          return;
        }
        out[id] = chord;
      }
    }
  };

  toml::table& tableIn(toml::table& parent, std::string_view name) {
    toml::node* node = parent.get(name);
    if (node == nullptr || !node->is_table()) {
      parent.insert_or_assign(name, toml::table{});
      node = parent.get(name);
    }
    return *node->as_table();
  }
} // namespace

namespace files_settings {
  std::variant<FilesSettings, FilesSettingsError> parse(std::string_view text) {
    const toml::parse_result parsed = toml::parse(text);
    if (!parsed) {
      const toml::parse_error& e = parsed.error();
      return FilesSettingsError{std::string(e.description()), static_cast<int>(e.source().begin.line)};
    }
    FilesSettings s;
    Reader r{parsed.table(), std::nullopt};
    r.choice("open", "click", kClicks, s.singleClick);
    r.choice("open", "start", kStarts, s.start);
    r.startFolder(s.startFolder);
    r.boolean("open", "restore_tabs", s.restoreTabs);
    r.choice("tabs", "bar", kTabBars, s.tabBar);
    r.choice("tabs", "new", kNewTabs, s.newTab);
    r.boolean("tabs", "full_path", s.fullPath);
    r.boolean("view", "folders_first", s.foldersFirst);
    r.boolean("view", "folder_sizes", s.folderSizes);
    r.boolean("view", "git_marks", s.gitMarks);
    r.choice("view", "typing", kTypings, s.typing);
    r.boolean("ask", "trash", s.askTrash);
    r.boolean("ask", "delete", s.askDelete);
    r.hidden(s.hidden);
    r.keys(s.keys);
    if (r.error) {
      return *r.error;
    }
    return s;
  }

  std::string write(const FilesSettings& s, std::string_view previous) {
    toml::table root;
    if (toml::parse_result parsed = toml::parse(previous)) {
      root = std::move(parsed).table();
    }
    auto& open = tableIn(root, "open");
    open.insert_or_assign("click", nameOf(kClicks, s.singleClick));
    open.insert_or_assign("start", nameOf(kStarts, s.start));
    open.insert_or_assign("start_folder", s.startFolder);
    open.insert_or_assign("restore_tabs", s.restoreTabs);
    auto& tabs = tableIn(root, "tabs");
    tabs.insert_or_assign("bar", nameOf(kTabBars, s.tabBar));
    tabs.insert_or_assign("new", nameOf(kNewTabs, s.newTab));
    tabs.insert_or_assign("full_path", s.fullPath);
    auto& view = tableIn(root, "view");
    view.insert_or_assign("folders_first", s.foldersFirst);
    view.insert_or_assign("folder_sizes", s.folderSizes);
    view.insert_or_assign("git_marks", s.gitMarks);
    view.insert_or_assign("typing", nameOf(kTypings, s.typing));
    auto& ask = tableIn(root, "ask");
    ask.insert_or_assign("trash", s.askTrash);
    ask.insert_or_assign("delete", s.askDelete);
    toml::array hidden;
    for (const std::string& id : s.hidden) {
      hidden.push_back(id);
    }
    tableIn(root, "sidebar").insert_or_assign("hidden", std::move(hidden));
    // Only the user's own keys are written: a later default change still reaches the user.
    toml::table keys;
    for (const auto& [id, chord] : s.keys) {
      keys.insert_or_assign(id, chord ? chordSpec(*chord) : std::string());
    }
    if (keys.empty()) {
      root.erase("keys");
    } else {
      root.insert_or_assign("keys", std::move(keys));
    }
    std::ostringstream out;
    out << "# Andromeda Files settings. Settings (Ctrl+,) edits this file; hand edits apply at once.\n" << root << '\n';
    return out.str();
  }
} // namespace files_settings
