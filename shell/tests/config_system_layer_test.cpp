#include "config/config_merge.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <string_view>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

  bool expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "config_system_layer_test: {}", message);
    }
    return condition;
  }

  void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << text;
  }

} // namespace

TEST_MAIN(config_system_layer) {
  const fs::path root = fs::temp_directory_path() / ("config_system_layer_test_" + std::to_string(::getpid()));
  const fs::path user = root / "home" / "andromeda" / "shell";
  const fs::path vendor = root / "vendor";
  const fs::path site = root / "site";
  write(user / "config.toml", "[bar]\nposition = \"bottom\"\n");
  write(site / "andromeda" / "shell" / "config.toml", "[bar]\nposition = \"left\"\nheight = 40\n");
  write(vendor / "andromeda" / "shell" / "config.toml", "[bar]\nheight = 30\nlayer = \"top\"\n");
  ::setenv("XDG_CONFIG_DIRS", (site.string() + ":relative/dir:" + vendor.string() + ":" + (root / "home").string()).c_str(), 1);

  bool ok = true;
  const auto dirs = andromeda::config::systemConfigDirs(user.string());
  ok &= expect(dirs.size() == 2, "relative entries and the user dir itself are skipped");

  const auto merged = andromeda::config::mergeConfigWithIncludes(user.string(), dirs).merged;
  ok &= expect(merged["bar"]["position"].value_or(std::string{}) == "bottom", "the user file wins over every system file");
  ok &= expect(merged["bar"]["height"].value_or(0) == 40, "an earlier XDG_CONFIG_DIRS entry wins over a later one");
  ok &= expect(merged["bar"]["layer"].value_or(std::string{}) == "top", "a key only a system file sets is kept");

  // Links are common in shared dotfiles; one that leads to itself has no file type to read and is left out.
  fs::create_symlink("loop.toml", user / "loop.toml");
  const auto withLoop = andromeda::config::mergeConfigWithIncludes(user.string(), dirs);
  ok &= expect(withLoop.firstError.empty(), "a link that leads to itself is no error");
  ok &= expect(withLoop.merged["bar"]["position"].value_or(std::string{}) == "bottom", "the files beside it still load");
  fs::remove(user / "loop.toml");

  const auto userOnly = andromeda::config::mergeConfigWithIncludes(user.string(), {}).merged;
  ok &= expect(!userOnly["bar"]["height"], "without system dirs only the user files merge");

  ::setenv("ANDROMEDA_SETUP_DIR", (root / "setup").c_str(), 1);
  write(root / "setup" / "shell.toml", "drop = [[\"bar\", \"height\"]]\n[settings.bar]\nposition = \"right\"\n");
  const auto withSetup = andromeda::config::mergeConfigWithIncludes(user.string(), dirs).merged;
  ok &= expect(withSetup["bar"]["position"].value_or(std::string{}) == "right", "the setup in use wins over the user file");
  ok &= expect(!withSetup["bar"]["height"], "a path the setup replaces is not read from the files under it");
  ok &= expect(withSetup["bar"]["layer"].value_or(std::string{}) == "top", "a path the setup does not name is kept");
  write(root / "setup" / "shell.toml", "drop = [");
  ok &= expect(!andromeda::config::mergeConfigWithIncludes(user.string(), dirs).firstError.empty(), "a damaged setup is an error");
  ::unsetenv("ANDROMEDA_SETUP_DIR");

  ::unsetenv("XDG_CONFIG_DIRS");
  const auto fallback = andromeda::config::systemConfigDirs(user.string());
  ok &= expect(fallback.size() == 1 && fallback[0] == fs::path("/etc/xdg/andromeda/shell"), "unset falls back to /etc/xdg");

  fs::remove_all(root);
  return ok ? 0 : 1;
}
