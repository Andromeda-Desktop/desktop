#include "launcher/app_provider.h"
#include "system/desktop_entry.h"
#include "tests/test_check.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {

  namespace fs = std::filesystem;

  void writeEntry(const fs::path& dir, std::string_view id, std::string_view name) {
    std::ofstream entry(dir / (std::string(id) + ".desktop"));
    entry << "[Desktop Entry]\nType=Application\nName=" << name << "\nExec=" << id << "\n";
  }

  bool contains(const std::vector<LauncherResult>& results, std::string_view title) {
    return std::ranges::find(results, title, &LauncherResult::title) != results.end();
  }

  std::vector<std::string> titles(const std::vector<LauncherResult>& results) {
    std::vector<std::string> out;
    for (const auto& r : results) {
      out.push_back(r.title);
    }
    return out;
  }

} // namespace

int main() {
  const fs::path root = fs::temp_directory_path() / ("noctalia-app-typo-" + std::to_string(getpid()));
  const fs::path applications = root / "data/applications";
  fs::create_directories(applications);
  writeEntry(applications, "probe-plimsoll", "Plimsoll Viewer");
  writeEntry(applications, "probe-quarnet", "Quarnet");
  writeEntry(applications, "probe-quarnix", "Quarnix");
  writeEntry(applications, "probe-quill", "Quill Zephyr");
  writeEntry(applications, "probe-offline", "Offline Imprese");
  writeEntry(applications, "probe-hyphen", "Alpha-Beta Gamma");
  writeEntry(applications, "probe-queue", "A A Queue");
  writeEntry(applications, "probe-buzz", "A A Buzz");
  writeEntry(applications, "probe-accent", "Café Studio Zephyr");
  writeEntry(applications, "probe-repeated-a", "A A A A A A A A A A Bz");
  writeEntry(applications, "probe-twin-a", "Prefix Twin");
  writeEntry(applications, "probe-twin-b", "Prefix Twin");
  setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
  setenv("XDG_DATA_DIRS", (root / "empty").c_str(), 1);
  setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
  setenv("XDG_CONFIG_DIRS", (root / "empty-config").c_str(), 1);

  AppProvider provider(nullptr, nullptr);
  provider.initialize();

  // The real apps of the machine also answer, so only the probes' places are checked.
  // Swapped letters still find the app, from the start of a word in its name.
  TEST_CHECK(contains(provider.query("plismoll"), "Plimsoll Viewer"));
  // Short queries allow no typo ("lpi" is "pli" with two letters swapped): too many names are one letter away.
  TEST_CHECK(!contains(provider.query("lpi"), "Plimsoll Viewer"));
  // A real match ranks above a misspelt one: "quarnet" is Quarnet, and two letters off Quarnix.
  const auto quarnet = titles(provider.query("quarnet"));
  const auto exact = std::ranges::find(quarnet, "Quarnet");
  const auto typo = std::ranges::find(quarnet, "Quarnix");
  TEST_CHECK(exact != quarnet.end() && typo != quarnet.end() && exact < typo);
  // Initials find a multi-word name.
  TEST_CHECK(titles(provider.query("qz")).front() == "Quill Zephyr");
  // Letters in order but neither a substring nor word starts: "fire" is not Offline Imprese.
  TEST_CHECK(!contains(provider.query("fire"), "Offline Imprese"));
  TEST_CHECK(contains(provider.query("imp"), "Offline Imprese"));

  // A matched prefix may cross punctuation before the next word.
  TEST_CHECK(contains(provider.query("alpha-bga"), "Alpha-Beta Gamma"));
  TEST_CHECK(contains(provider.query("aaq"), "A A Queue"));
  TEST_CHECK(!contains(provider.query("aaz"), "A A Buzz"));
  // Preserve byte-based word boundaries and UTF-8 fuzzy scoring: an ASCII-started prefix can include an accent.
  TEST_CHECK(contains(provider.query("cafés"), "Café Studio Zephyr"));
  TEST_CHECK(!contains(provider.query("éz"), "Café Studio Zephyr"));
  // Repeated letters with a final impossible prefix (one is a subsequence, the other lacks its final letter).
  TEST_CHECK(!contains(provider.query("aaaaaaaaaaz"), "A A A A A A A A A A Bz"));
  TEST_CHECK(!contains(provider.query("aaaaaaaaaax"), "A A A A A A A A A A Bz"));
  const auto twins = provider.query("prefix twin");
  const auto twinA = std::ranges::find(twins, (applications / "probe-twin-a.desktop").string(), &LauncherResult::id);
  const auto twinB = std::ranges::find(twins, (applications / "probe-twin-b.desktop").string(), &LauncherResult::id);
  TEST_CHECK(twinA != twins.end() && twinB != twins.end() && twinA < twinB && twinA->score == twinB->score);

  fs::remove_all(root);
  return 0;
}
