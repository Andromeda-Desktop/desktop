#include "idle/away_cameras.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdlib.h>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

  void open(const fs::path& proc, const std::string& pid, const std::string& fd, const std::string& target) {
    fs::create_directories(proc / pid / "fd");
    fs::create_symlink(target, proc / pid / "fd" / fd);
  }

} // namespace

TEST_MAIN(away_cameras) {
  std::string dir = (fs::temp_directory_path() / "away-cameras-XXXXXX").string();
  TEST_CHECK(::mkdtemp(dir.data()) != nullptr);
  const fs::path proc = dir;
  open(proc, "100", "0", "/dev/null");
  open(proc, "100", "7", "/dev/video0");
  open(proc, "100", "8", "/dev/video0"); // once
  open(proc, "200", "3", "/home/me/video0");
  open(proc, "300", "3", "/dev/video2");
  open(proc, "self", "3", "/dev/video0");
  fs::create_directories(proc / "400"); // no fd folder: somebody else's
  auto holders = cameraHolders(proc);
  std::ranges::sort(holders);
  TEST_CHECK((holders == std::vector<std::uint32_t>{100, 300}));
  TEST_CHECK(cameraHolders(proc / "gone").empty());

  // The list of an earlier shell stays: only a listed unit is freed when the person is back.
  const std::vector<std::string> found{"app-b.scope", "app-c.scope"};
  TEST_CHECK(withListedUnits(found, proc / "list") == found);
  std::ofstream(proc / "list") << "app-a.scope\napp-b.scope\n";
  TEST_CHECK(
      (withListedUnits(found, proc / "list") == std::vector<std::string>{"app-b.scope", "app-c.scope", "app-a.scope"})
  );
  fs::remove_all(proc);
  return 0;
}
