// Outline fixtures: each sample under the directory given as argv[1] has a `<sample>.outline` beside it, one expected
// label per line, in order. A sample whose outline file is empty expects no outline.
#include "languages.h"
#include "syntax.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {
  int failures = 0;

  std::string read(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::stringstream whole;
    whole << file.rdbuf();
    return whole.str();
  }

  void run(const std::filesystem::path& sample) {
    const auto text = read(sample);
    const auto language = editor::detectLanguage(sample, text);
    const auto label = sample.filename().string() + " (" + std::string(language) + ")";
    std::vector<std::string> expected;
    std::istringstream lines(read(std::filesystem::path(sample) += ".outline"));
    for (std::string line; std::getline(lines, line);) expected.push_back(line);
    const auto found = editor::outline(language, text);
    if (!found) {
      std::fprintf(stderr, "FAIL: %s: the parse ran out of time\n", label.c_str());
      ++failures;
      return;
    }
    std::vector<std::string> actual;
    for (const auto& [name, offset] : *found) {
      if (offset >= text.size() || !std::string_view(text).substr(offset).starts_with(name)) {
        std::fprintf(stderr, "FAIL: %s: \"%s\" is not at byte %zu\n", label.c_str(), name.c_str(), offset);
        ++failures;
      }
      actual.push_back(name);
    }
    if (actual == expected) return;
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n  expected:\n", label.c_str());
    for (const auto& line : expected) std::fprintf(stderr, "    %s\n", line.c_str());
    std::fprintf(stderr, "  found:\n");
    for (const auto& line : actual) std::fprintf(stderr, "    %s\n", line.c_str());
  }
}

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  std::vector<std::filesystem::path> samples;
  for (const auto& entry : std::filesystem::directory_iterator(argv[1]))
    if (entry.is_regular_file() && entry.path().extension() != ".outline") samples.push_back(entry.path());
  std::ranges::sort(samples);
  if (samples.empty()) {
    std::fprintf(stderr, "FAIL: no samples in %s\n", argv[1]);
    return 1;
  }
  for (const auto& sample : samples) run(sample);
  std::fprintf(stderr, "%zu samples, %d failed\n", samples.size(), failures);
  return failures == 0 ? 0 : 1;
}
