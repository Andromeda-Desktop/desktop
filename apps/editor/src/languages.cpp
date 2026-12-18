#include "languages.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>

namespace editor {
  namespace {
    using Names = std::span<const std::string_view>;
    constexpr std::array<std::string_view, 1> txt{".txt"};
    constexpr std::array<std::string_view, 2> markdown{".md", ".markdown"};
    constexpr std::array<std::string_view, 2> c{".c", ".h"};
    constexpr std::array<std::string_view, 8> cpp{".cpp", ".hpp", ".cc", ".hh", ".cxx", ".hxx", ".ipp", ".inl"};
    constexpr std::array<std::string_view, 2> python{".py", ".pyi"};
    constexpr std::array<std::string_view, 1> pythonRun{"python"};
    constexpr std::array<std::string_view, 1> rust{".rs"};
    constexpr std::array<std::string_view, 4> json{".json", ".jsonc", ".geojson", ".webmanifest"};
    constexpr std::array<std::string_view, 1> toml{".toml"};
    constexpr std::array<std::string_view, 3> tomlNames{"Cargo.lock", "uv.lock", "Pipfile"};
    constexpr std::array<std::string_view, 2> yaml{".yaml", ".yml"};
    constexpr std::array<std::string_view, 4> shell{".sh", ".bash", ".zsh", ".ksh"};
    constexpr std::array<std::string_view, 7> shellNames{".bashrc", ".bash_profile", ".bash_logout", ".profile",
                                                         ".zshrc", ".zprofile", "PKGBUILD"};
    constexpr std::array<std::string_view, 5> shellRun{"sh", "bash", "zsh", "dash", "ksh"};
    constexpr std::array<std::string_view, 4> javascript{".js", ".mjs", ".cjs", ".jsx"};
    constexpr std::array<std::string_view, 3> javascriptRun{"node", "nodejs", "deno"};
    constexpr std::array<std::string_view, 3> typescript{".ts", ".mts", ".cts"};
    constexpr std::array<std::string_view, 1> tsx{".tsx"};
    constexpr std::array<std::string_view, 3> html{".html", ".htm", ".xhtml"};
    constexpr std::array<std::string_view, 1> css{".css"};
    constexpr std::array<std::string_view, 1> go{".go"};
    constexpr std::array<std::string_view, 1> lua{".lua"};
    constexpr std::array<std::string_view, 2> luaRun{"lua", "luajit"};
    constexpr std::array<std::string_view, 1> make{".mk"};
    constexpr std::array<std::string_view, 3> makeNames{"Makefile", "makefile", "GNUmakefile"};
    constexpr std::array<std::string_view, 1> makeRun{"make"};
    constexpr std::array<std::string_view, 2> diff{".diff", ".patch"};
    constexpr std::array<std::string_view, 8> ini{".ini", ".cfg", ".desktop", ".service", ".socket", ".timer",
                                                  ".mount", ".target"};
    constexpr std::array<std::string_view, 2> iniNames{".gitconfig", ".editorconfig"};
    constexpr std::array<std::string_view, 1> log{".log"};

    constexpr std::array<Language, 21> table{{
        {"Plain text", txt, {}, {}},
        {"Markdown", markdown, {}, {}, "<!-- ", " -->"},
        {"C", c, {}, {}, "// "},
        {"C++", cpp, {}, {}, "// "},
        {"CSS", css, {}, {}, "/* ", " */"},
        {"Diff", diff, {}, {}},
        {"Go", go, {}, {}, "// "},
        {"HTML", html, {}, {}, "<!-- ", " -->"},
        {"INI", ini, iniNames, {}, "# "},
        {"JavaScript", javascript, {}, javascriptRun, "// "},
        {"JSON", json, {}, {}},
        {"Log", log, {}, {}},
        {"Lua", lua, {}, luaRun, "-- "},
        {"Makefile", make, makeNames, makeRun, "# "},
        {"Python", python, {}, pythonRun, "# "},
        {"Rust", rust, {}, {}, "// "},
        {"Shell", shell, shellNames, shellRun, "# "},
        {"TOML", toml, tomlNames, {}, "# "},
        {"TSX", tsx, {}, {}, "// "},
        {"TypeScript", typescript, {}, {}, "// "},
        {"YAML", yaml, {}, {}, "# "},
    }};

    bool has(Names names, std::string_view name) { return std::ranges::find(names, name) != names.end(); }

    // `#!/usr/bin/env -S python3.12 -u` names "python": env, its flags and VAR=value are skipped; versions drop.
    std::string interpreter(std::string_view head) {
      if (!head.starts_with("#!")) return {};
      head = head.substr(2, head.find('\n') == std::string_view::npos ? std::string_view::npos : head.find('\n') - 2);
      std::string_view word;
      bool viaEnv = false;
      for (std::size_t at = 0; at < head.size();) {
        const auto start = head.find_first_not_of(" \t\r", at);
        if (start == std::string_view::npos) break;
        const auto end = std::min(head.find_first_of(" \t\r", start), head.size());
        word = head.substr(start, end - start);
        at = end;
        word = word.substr(word.rfind('/') == std::string_view::npos ? 0 : word.rfind('/') + 1);
        if (word == "env") viaEnv = true;
        else if (!viaEnv || (!word.starts_with('-') && !word.contains('='))) break;
        word = {};
      }
      std::string name(word);
      while (!name.empty() && (std::isdigit(static_cast<unsigned char>(name.back())) != 0 || name.back() == '.'))
        name.pop_back();
      return name;
    }
  }

  std::span<const Language> languages() { return table; }

  const Language& languageNamed(std::string_view name) {
    const auto it = std::ranges::find(table, name, &Language::name);
    return it == table.end() ? table.front() : *it;
  }

  std::string_view detectLanguage(const std::filesystem::path& path, std::string_view head) {
    const auto name = path.filename().string();
    for (const auto& language : table)
      if (has(language.filenames, name)) return language.name;
    auto extension = path.extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (!extension.empty())
      for (const auto& language : table)
        if (has(language.extensions, extension)) return language.name;
    if (const auto run = interpreter(head.substr(0, 256)); !run.empty())
      for (const auto& language : table)
        if (has(language.interpreters, run)) return language.name;
    return table.front().name;
  }

  std::string_view languageForTag(std::string_view tag) {
    std::string lower(tag);
    std::ranges::transform(lower, lower.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (lower.empty()) return {};
    for (const auto& language : table) {
      std::string name(language.name);
      std::ranges::transform(name, name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
      if (name == lower || has(language.extensions, "." + lower) || has(language.interpreters, lower))
        return language.name;
    }
    return {};
  }
}
