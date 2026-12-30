// The lists that Files keeps (starred, tags): a file with a typing error or a bad entry is kept before the next change
// takes its place, and a change is seen at once while it is written off the calling thread.
#include "starred.h"
#include "state_file.h"
#include "tags.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <nlohmann/json.hpp>
#include <print>
#include <sstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  int failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "state_file_test: {}", what);
      ++failures;
    }
  }

  void put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << text;
  }

  std::string textOf(const fs::path& path) {
    std::ifstream in(path);
    std::ostringstream text;
    text << in.rdbuf();
    return std::move(text).str();
  }

  void written() {
    std::promise<void> done;
    andromeda::runFileOpAsync([&done] {
      done.set_value();
      return true;
    });
    done.get_future().wait();
  }

  void saveList(const fs::path& path, const nlohmann::json& list) {
    saveStateJson(path, list, -1, [](const nlohmann::json& old) { return old.is_array(); });
  }
} // namespace

TEST_MAIN(state_file) {
  char tmpl[] = "/tmp/files-state-XXXXXX";
  const fs::path root = ::mkdtemp(tmpl);
  ::setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
  ::setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);

  const fs::path stars = root / "data/andromeda/files/starred.json";
  const std::string broken = "[\"/home/a\", \"/home/b\",]";
  put(stars, broken);
  {
    Starred starred;
    expect(starred.toggle({"/home/c"}), "a star is not set");
    written();
    expect(textOf(stars.string() + ".broken") == broken, "a list of stars with a typing error is lost");
    expect(textOf(stars).contains("/home/c"), "the new star is not saved");
    starred.toggle({"/home/d"});
    expect(Starred().contains("/home/c") && Starred().contains("/home/d"), "a star on its way is not read back");
    written();
    expect(!fs::exists(stars.string() + ".broken-2"), "a good list is kept as .broken");
  }

  // A second damage keeps the first copy; so does one bad entry beside good ones.
  const std::string mixed = "[\"/home/e\", 7]";
  put(stars, mixed);
  {
    Starred starred;
    expect(starred.contains("/home/e"), "a good star beside a bad entry is lost");
    starred.toggle({"/home/f"});
  }
  written();
  expect(textOf(stars.string() + ".broken") == broken && textOf(stars.string() + ".broken-2") == mixed,
         "a list with a bad entry is not kept beside the first copy");

  // The copy cannot be made, its name would be too long: the old text stays.
  const fs::path longName = root / (std::string(250, 'n'));
  put(longName, "{\"a\": 1}");
  saveList(longName, nlohmann::json::array());
  written();
  expect(textOf(longName) == "{\"a\": 1}", "a list that cannot be kept is overwritten");

  const std::string tags = "[{\"name\": \"Trip\", \"color\": \"#112233\"}";
  put(tagConfigPath(), tags);
  saveTagConfig(loadTagConfig());
  written();
  expect(textOf(tagConfigPath().string() + ".broken") == tags, "tags with a typing error are lost");

  // A bad tag is left out and kept in the copy; a key of a newer version stays with its tag.
  const std::string newer = R"([{"name":"Trip","color":"#112233","sidebar":false,"emoji":"x"},{"name":7}])";
  put(tagConfigPath(), newer);
  const auto loaded = loadTagConfig();
  expect(loaded.size() == 1 && loaded.front().name == "Trip" && !loaded.front().sidebar, "a good tag is not read");
  saveTagConfig(loaded);
  written();
  expect(textOf(tagConfigPath().string() + ".broken-2") == newer, "tags with a bad entry are lost");
  expect(textOf(tagConfigPath()).contains("\"emoji\": \"x\""), "a key of a newer version is dropped");

  // An object where a list belongs, an empty file, a null and no file.
  const fs::path file = root / "x.json";
  const auto save = [&](const std::string& old) {
    put(file, old);
    saveList(file, nlohmann::json::array({1}));
    written();
  };
  save("{\"a\": 1}");
  expect(textOf(file.string() + ".broken") == "{\"a\": 1}" && textOf(file) == "[1]\n", "an object is lost");
  fs::remove(file.string() + ".broken");
  save("");
  save("null");
  expect(!fs::exists(file.string() + ".broken"), "a file that holds nothing is kept");
  fs::remove(file);
  saveList(file, nlohmann::json::array({1}));
  written();
  expect(textOf(file) == "[1]\n", "a new file is not written");

  fs::remove_all(root);
  if (failures == 0) {
    std::println("state_file_test: all passed");
  }
  return failures == 0 ? 0 : 1;
}
