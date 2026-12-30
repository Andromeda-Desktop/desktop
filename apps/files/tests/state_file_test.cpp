// The lists that Files keeps (starred, tags): a file with a typing error reads as empty, and the next change keeps it.
#include "starred.h"
#include "state_file.h"
#include "tags.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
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
    expect(textOf(stars.string() + ".bad") == broken, "a list of stars with a typing error is lost");
    expect(textOf(stars).contains("/home/c"), "the new star is not saved");
    fs::remove(stars.string() + ".bad");
    starred.toggle({"/home/d"});
    expect(!fs::exists(stars.string() + ".bad"), "a good list is kept as .bad");
    expect(Starred().contains("/home/c") && Starred().contains("/home/d"), "the stars are not read back");
  }

  // The copy cannot be made: the old text stays.
  put(stars, broken);
  fs::create_directories(stars.string() + ".bad/in-the-way");
  Starred().toggle({"/home/c"});
  expect(textOf(stars) == broken, "a list that cannot be kept is overwritten");

  const std::string tags = "[{\"name\": \"Trip\", \"color\": \"#112233\"}";
  put(tagConfigPath(), tags);
  expect(saveTagConfig(loadTagConfig()) && textOf(tagConfigPath().string() + ".bad") == tags,
         "tags with a typing error are lost");

  // An object where a list belongs, an empty file and no file.
  const fs::path file = root / "x.json";
  put(file, "{\"a\": 1}");
  expect(writeStateJson(file, nlohmann::json::array()) && fs::exists(file.string() + ".bad"), "an object is lost");
  fs::remove(file.string() + ".bad");
  put(file, "");
  expect(writeStateJson(file, nlohmann::json::array({1})) && !fs::exists(file.string() + ".bad"), "an empty file is kept");
  fs::remove(file);
  expect(writeStateJson(file, nlohmann::json::array({1})) && textOf(file) == "[1]\n", "a new file is not written");

  fs::remove_all(root);
  if (failures == 0) {
    std::println("state_file_test: all passed");
  }
  return failures == 0 ? 0 : 1;
}
