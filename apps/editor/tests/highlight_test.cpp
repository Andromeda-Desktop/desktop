// Highlight fixtures in tree-sitter's assertion format, one file per sample under the directory given as argv[1].
// An assertion line is a comment opener (or none) then `<-` (the opener's column) or carets (their columns), then
// one or more `@name` / `!@name`; it points at the code line above and is removed before highlighting. An assertion
// passes when any highlight covering the position has the name (`!`: none has it).
#include "languages.h"
#include "syntax.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace {
  struct Assertion {
    std::size_t line, column, source;
    std::string name;
    bool negative;
  };

  int failures = 0;

  void fail(const std::string& message) {
    std::fprintf(stderr, "FAIL: %s\n", message.c_str());
    ++failures;
  }

  void run(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::stringstream whole;
    whole << file.rdbuf();
    const auto text = whole.str();
    static const std::regex assertion(R"(^(\s*)(//|#|--|;|/\*|<!--|%)?\s*(<-|\^+)((\s+!?@[\w.]+)+)\s*(\*/|-->)?\s*$)");
    static const std::regex name(R"((!?)@([\w.]+))");
    std::string code;
    std::vector<std::size_t> lineStarts;
    std::vector<Assertion> assertions;
    std::istringstream lines(text);
    std::size_t number = 0;
    for (std::string line; std::getline(lines, line);) {
      ++number;
      std::smatch parts;
      if (!lineStarts.empty() && std::regex_match(line, parts, assertion)) {
        std::vector<std::size_t> columns;
        if (parts[3] == "<-") {
          columns.push_back(static_cast<std::size_t>(parts.length(1)));
        } else {
          for (auto at = static_cast<std::size_t>(parts.position(3)); at < line.size() && line[at] == '^'; ++at)
            columns.push_back(at);
        }
        const auto names = parts[4].str();
        for (std::sregex_iterator it(names.begin(), names.end(), name), end; it != end; ++it)
          for (const auto column : columns)
            assertions.push_back({lineStarts.size() - 1, column, number, (*it)[2].str(), (*it)[1].length() > 0});
        continue;
      }
      lineStarts.push_back(code.size());
      code += line;
      code += '\n';
    }
    const auto language = editor::detectLanguage(path, code);
    const auto label = path.parent_path().filename().string() + "/" + path.filename().string();
    if (assertions.empty()) return fail(label + ": no assertions");
    const auto painted = editor::highlights(language, code);
    if (!painted) return fail(label + " (" + std::string(language) + "): " + painted.error());
    for (const auto& a : assertions) {
      const auto at = lineStarts[a.line] + a.column;
      std::string actual;
      bool found = false;
      for (const auto& h : *painted) {
        if (h.start > at || at >= h.end) continue;
        actual += (actual.empty() ? "" : " ") + std::string(h.name);
        found = found || h.name == a.name;
      }
      if (found == a.negative)
        fail(std::format("{}:{}: expected {}@{} at column {}, found [{}]", label, a.source, a.negative ? "!" : "",
                         a.name, a.column, actual));
    }
  }
}

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  std::vector<std::filesystem::path> files;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(argv[1]))
    if (entry.is_regular_file()) files.push_back(entry.path());
  std::ranges::sort(files);
  if (files.empty()) {
    std::fprintf(stderr, "FAIL: no fixtures in %s\n", argv[1]);
    return 1;
  }
  for (const auto& path : files) run(path);
  std::fprintf(stderr, "%zu fixtures, %d failed assertions\n", files.size(), failures);
  return failures == 0 ? 0 : 1;
}
