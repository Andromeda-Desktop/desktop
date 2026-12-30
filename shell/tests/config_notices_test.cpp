// A config error found before the notices are set is shown once they are, and closed when the file is right again.

#include "bar/bar_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "tests/test_main.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  int g_failures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "config_notices: FAIL: {}", message);
      ++g_failures;
    }
  }

  void writeFile(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    out << content;
  }

  void runDeferred() {
    for (auto& call : DeferredCall::takePending()) {
      call();
    }
  }

} // namespace

TEST_MAIN(config_notices) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("config-notices-" + std::to_string(::getpid()));
  std::filesystem::remove_all(root);
  const std::filesystem::path file = root / "config" / "andromeda" / "shell" / "config.toml";
  writeFile(file, "[shell\n");
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);

  {
    ConfigService config;
    std::vector<ConfigNotice> shown;
    std::vector<std::uint32_t> closed;
    config.setNotices({
        .show =
            [&](ConfigNotice notice) {
              shown.push_back(std::move(notice));
              return static_cast<std::uint32_t>(shown.size());
            },
        .close = [&](std::uint32_t id) { closed.push_back(id); },
    });
    runDeferred();
    expect(shown.size() == 1, "the error found at start is shown once");
    expect(!shown.empty() && shown.front().critical, "a config error is critical");
    expect(closed.empty(), "the notice stays while the file is wrong");

    writeFile(file, "[shell]\n");
    config.forceReload();
    runDeferred();
    expect(shown.size() == 1, "a right file shows nothing");
    expect(closed == std::vector<std::uint32_t>{1}, "a right file closes the notice");

    writeFile(file, "[bar.kept]\n");
    config.forceReload();
    runDeferred();
    const auto good = config.config();
    writeFile(file, "[bar.kept\n");
    config.forceReload();
    runDeferred();
    expect(shown.size() == 2, "a file that breaks later is shown");
    expect(bars(config.config()) == bars(good), "the last right settings stay while the file is wrong");
  }

  std::filesystem::remove_all(root);
  return g_failures == 0 ? 0 : 1;
}
