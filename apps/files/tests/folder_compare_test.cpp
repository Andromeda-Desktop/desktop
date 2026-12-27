#include "folder_compare.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <print>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

int main() {
  int failures = 0;
  const auto expect = [&](bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "folder_compare_test: {}", what);
      ++failures;
    }
  };
  char tmpl[] = "/tmp/folder-compare-XXXXXX";
  const fs::path root = ::mkdtemp(tmpl);
  const fs::path a = root / "a";
  const fs::path b = root / "b";
  const auto put = [](const fs::path& file, const char* text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file) << text;
  };
  put(a / "same", "1");
  put(b / "same", "1");
  put(a / "only-a", "1");
  put(a / "sub/deep-a", "1");
  put(b / "sub/deep-b", "1");
  put(b / "only-b", "1");
  fs::last_write_time(b / "same", fs::last_write_time(a / "same"));

  using Plan = std::map<fs::path, std::vector<fs::path>>;
  const auto r = folder_compare::compare(a, b, false);
  expect(r.leftRoot == a && r.rightRoot == b, "the result does not say what was compared");
  expect(folder_compare::syncPlan(r, true) == Plan{{b / "", {a / "only-a"}}, {b / "sub", {a / "sub/deep-a"}}},
         "left to right does not copy what the right side lacks, between the compared folders");
  expect(folder_compare::syncPlan(r, false) == Plan{{a / "", {b / "only-b"}}, {a / "sub", {b / "sub/deep-b"}}},
         "right to left does not copy what the left side lacks, between the compared folders");
  // While a compare runs, the window holds no result: nothing of the one before may be sent.
  expect(folder_compare::syncPlan({}, true).empty(), "an empty result copies something");

  fs::remove_all(root);
  if (failures == 0) {
    std::println("folder_compare_test: all passed");
  }
  return failures == 0 ? 0 : 1;
}
