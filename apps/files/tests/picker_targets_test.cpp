#include "picker_targets.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace {
  void expect(bool ok, std::string_view what) {
    if (!ok) {
      std::cerr << "picker_targets_test: " << what << '\n';
      std::exit(1);
    }
  }
}

TEST_MAIN(picker_targets) {
  char path[] = "/tmp/andromeda-picker-batch-XXXXXX";
  expect(::mkdtemp(path) != nullptr, "create scratch directory");
  const fs::path dir = path;
  std::ofstream(dir / "report.txt") << "existing";
  fs::create_symlink(dir / "missing.txt", dir / "picture.jpg");
  const std::vector<fs::path> names{"report.txt", "report.txt", "report (2).txt", "picture.jpg", "other", "OTHER"};
  const auto planned = pickerTargets::forBatch(dir, names);
  expect(planned == std::vector<fs::path>{dir / "report (3).txt", dir / "report (4).txt", dir / "report (2).txt",
                                         dir / "picture (2).jpg", dir / "other", dir / "OTHER (2)"},
         "plan preserves ordering, unrelated paths, explicit original names and case-insensitive uniqueness");
  expect(!fs::exists(dir / "report (3).txt") && fs::is_symlink(dir / "picture.jpg"), "planning creates or changes nothing");
  expect(!pickerTargets::forBatch(dir, std::vector<fs::path>{"..", "okay.txt"}), "not a basename");
  expect(!pickerTargets::forBatch(dir, std::vector<fs::path>{"a/b.txt"}), "must not project another path");
  expect(!pickerTargets::forBatch(dir, std::vector<fs::path>{std::string("a\0b", 3)}), "reject interior NUL");
  expect(!pickerTargets::forBatch(dir / "vanished", names), "missing destination is not an empty folder");
  expect(!pickerTargets::forBatch(dir / "report.txt", names), "regular file is not a folder");
  expect(pickerTargets::forCopy(dir, "report.txt") == dir / "report (2).txt", "offer unused numbered sibling");
  fs::create_directory(dir / "report (2).txt");
  expect(pickerTargets::forCopy(dir, "report.txt") == dir / "report (3).txt",
         "re-offer from the original basename when a simulated later collision occupies the first offer");
  fs::remove(dir / "report.txt");
  fs::create_symlink("unrelated-target", dir / "report (3).txt");
  expect(pickerTargets::forCopy(dir, "report.txt") == dir / "report (4).txt" &&
             !fs::exists(dir / "report.txt") && fs::is_symlink(dir / "report (3).txt"),
         "never re-offer the first basename and preserve occupied directory entries");

  ::setenv("HOME", (dir / "home").c_str(), 1);
  ::unsetenv("XDG_DATA_HOME");
  ::setenv("XDG_CONFIG_HOME", (dir / "home/settings").c_str(), 1);
  fs::create_directories(dir / "home/.config/autostart");
  fs::create_directories(dir / "home/Documents");
  fs::create_directory_symlink(dir / "home/.config", dir / "home/Documents/link");
  expect(!pickerTargets::hiddenPlace(dir / "home/Documents/x.desktop"), "an ordinary folder asks nothing");
  expect(!pickerTargets::hiddenPlace(dir / "home"), "the home folder asks nothing");
  expect(!pickerTargets::hiddenPlace(dir / "report.txt"), "a place outside the home folder asks nothing");
  expect(pickerTargets::hiddenPlace(dir / "home/.config/autostart/x.desktop"), "a hidden folder asks");
  expect(pickerTargets::hiddenPlace(dir / "home/.profile"), "a hidden file asks");
  expect(pickerTargets::hiddenPlace(dir / "home/Documents/link/autostart/x.desktop"), "a link to a hidden folder asks");
  expect(pickerTargets::hiddenPlace(dir / "home/settings/x"), "the configuration folder asks under any name");

  fs::remove_all(dir);
  std::cout << "picker_targets_test: ok\n";
  return 0;
}
