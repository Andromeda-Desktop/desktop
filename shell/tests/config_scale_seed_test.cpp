// The shell scale keys are the only user keys; the compositor's appearance.ui_scale and corner_scale mirror them. A
// shell key that no config file sets takes the compositor's value once, clamped to the shell range.
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/look_settings.h"
#include "config/config_types.h"
#include "protocols/async_file_writer.h"
#include "tests/async_file_wait.h"
#include "tests/test_main.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <print>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>

namespace {

  int g_failures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "config_scale_seed: FAIL: {}", message);
      ++g_failures;
    }
  }

  void writeFile(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    out << content;
  }

  std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  bool waitForWrite(const std::filesystem::path& path) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (andromeda::pendingFileText(path)) {
      if (std::chrono::steady_clock::now() >= deadline) {
        std::println(stderr, "config_scale_seed: override write did not settle");
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
  }

  bool near(float a, float b) { return std::abs(a - b) < 1.0e-4F; }

  // `saved` says the compositor's settings file holds the keys.
  void batch(ConfigService& config, std::string uiScale, std::string cornerScale, bool saved = true) {
    const std::map<std::string, std::string, std::less<>> values{
        {"appearance.ui_scale", std::move(uiScale)}, {"appearance.corner_scale", std::move(cornerScale)}};
    config.seedScalesFromCompositor(
        [&values](std::string_view key) {
          const auto it = values.find(key);
          return it != values.end() ? it->second : std::string();
        },
        [saved](std::string_view) { return saved; }
    );
  }

} // namespace

TEST_MAIN(config_scale_seed) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("noctalia-scale-seed-" + std::to_string(::getpid()));
  removeTree(root);
  const std::filesystem::path configFile = root / "config" / "andromeda" / "shell" / "config.toml";
  const std::filesystem::path overridesFile = root / "state" / "andromeda" / "shell" / "overrides.toml";
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
  ::unsetenv("ANDROMEDA_STATE_HOME");
  ::unsetenv("NOCTALIA_STATE_HOME");

  writeFile(configFile, "[dock]\nenabled = false\n");
  {
    ConfigService config;
    batch(config, "1.25", "0.5");
    expect(
        near(accessibilitySettings(config.config()).uiScale, 1.25F), "an unset ui_scale did not take the compositor value"
    );
    expect(near(lookSettings(config.config()).cornerRadiusScale, 0.5F), "an unset corner scale did not take the compositor value");
    batch(config, "1.4", "1.5");
    expect(
        near(accessibilitySettings(config.config()).uiScale, 1.25F), "a later batch (the shell's own mirror) seeded again"
    );
  }
  if (!waitForWrite(overridesFile)) {
    return 1;
  }
  {
    ConfigService restarted;
    batch(restarted, "1.4", "1.5");
    expect(
        near(accessibilitySettings(restarted.config()).uiScale, 1.25F), "a seeded key was replaced at the next start"
    );
    expect(near(lookSettings(restarted.config()).cornerRadiusScale, 0.5F), "a seeded corner scale was replaced at the next start");
  }

  std::filesystem::remove(overridesFile);
  writeFile(configFile, "[accessibility]\nui_scale = 1.1\n");
  {
    ConfigService config;
    batch(config, "1.4", "3");
    expect(near(accessibilitySettings(config.config()).uiScale, 1.1F), "a ui_scale the config file sets was replaced");
    expect(near(lookSettings(config.config()).cornerRadiusScale, 2.0F), "the compositor corner scale was not clamped to the shell range");
    if (!waitForWrite(overridesFile)) {
      return 1;
    }
  }

  std::filesystem::remove(overridesFile);
  writeFile(configFile, "[dock]\nenabled = false\n");
  {
    ConfigService config;
    batch(config, "9", "1");
    expect(
        near(accessibilitySettings(config.config()).uiScale, 1.5F),
        "the compositor ui scale was not clamped to the shell range"
    );
    if (!waitForWrite(overridesFile)) {
      return 1;
    }
    expect(!readFile(overridesFile).contains("corner_radius_scale"), "a value equal to the shell default was written");
  }

  std::filesystem::remove(overridesFile);
  {
    ConfigService config;
    batch(config, "abc", "");
    expect(
        near(accessibilitySettings(config.config()).uiScale, Tokens::interfaceDefaultScale),
        "an unparsable compositor value changed the shell key"
    );
    if (!waitForWrite(overridesFile)) {
      return 1;
    }
    expect(!readFile(overridesFile).contains("scale"), "an unparsable compositor value was written");
  }

  std::filesystem::remove(overridesFile);
  {
    ConfigService config;
    batch(config, "1", "1");
    expect(near(accessibilitySettings(config.config()).uiScale, 1.0F), "a compositor ui scale of 1 chosen by the user was lost");
    if (!waitForWrite(overridesFile)) {
      return 1;
    }
  }

  // The upgrade: an older compositor's default 1, which nobody saved, is not written over the new default.
  std::filesystem::remove(overridesFile);
  {
    ConfigService config;
    batch(config, "1", "1", false);
    expect(
        near(accessibilitySettings(config.config()).uiScale, Tokens::interfaceDefaultScale),
        "an older compositor's default ui scale replaced the new default"
    );
  }

  removeTree(root);
  if (g_failures != 0) {
    std::println(stderr, "config_scale_seed: {} failure(s)", g_failures);
    return 1;
  }
  std::println("config_scale_seed: ok");
  return 0;
}
