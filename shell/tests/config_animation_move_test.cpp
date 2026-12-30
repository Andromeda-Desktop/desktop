// [shell.animation] moved to the compositor's animation.enabled and animation.speed, and [shell.screen_corners] to its
// screen_corners.enabled and screen_corners.size. Settings values in the overrides file move to the compositor once; a
// config file that still has the section loads.
#include "config/config_service.h"
#include "config/config_types.h"
#include "dock/dock_settings.h"
#include "protocols/async_file_writer.h"
#include "tests/async_file_wait.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <print>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

  int g_failures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "config_animation_move: FAIL: {}", message);
      ++g_failures;
    }
  }

  // ConfigService saves on the background writer; the file is read or replaced only once its queued write landed.
  void awaitLanded(const std::filesystem::path& path) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (andromeda::pendingFileText(path)) {
      if (std::chrono::steady_clock::now() > deadline) {
        expect(false, "a queued write of the overrides file did not land within 5 s");
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }

  void writeFile(const std::filesystem::path& path, std::string_view content) {
    awaitLanded(path);
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    out << content;
  }

  std::string readFile(const std::filesystem::path& path) {
    awaitLanded(path);
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  using Writes = std::vector<std::pair<std::string, std::string>>;

  // The compositor end of dsk_settings_manager_v1: it holds values, and a set lands only when it accepts it.
  struct Compositor {
    std::map<std::string, std::string, std::less<>> values{
        {"animation.enabled", "true"},
        {"animation.speed", "1"},
        {"screen_corners.enabled", "false"},
        {"screen_corners.size", "32"},
    };
    Writes received;

    // One settings batch; returns the sets the shell sent in reply.
    Writes batch(ConfigService& config, std::string_view failure = {}) {
      Writes sent;
      config.moveLegacyCompositorSettings(
          [this](std::string_view key) {
            const auto it = values.find(key);
            return it != values.end() ? it->second : std::string();
          },
          failure, [&sent](const std::string& key, const std::string& value) { sent.emplace_back(key, value); }
      );
      received.insert(received.end(), sent.begin(), sent.end());
      return sent;
    }

    void accept() {
      for (const auto& [key, value] : received) {
        values.insert_or_assign(key, value);
      }
      received.clear();
    }
  };

} // namespace

TEST_MAIN(config_animation_move) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("noctalia-animation-move-" + std::to_string(::getpid()));
  removeTree(root);
  const std::filesystem::path configFile = root / "config" / "andromeda" / "shell" / "config.toml";
  const std::filesystem::path overridesFile = root / "state" / "andromeda" / "shell" / "overrides.toml";
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
  ::unsetenv("ANDROMEDA_STATE_HOME");
  ::unsetenv("NOCTALIA_STATE_HOME");

  writeFile(configFile, "[dock]\nenabled = false\n\n[shell.animation]\nenabled = false\nspeed = 3.0\n");
  writeFile(overridesFile, "[shell.animation]\nenabled = false\nspeed = 2.0\n\n[dock]\nshow_running = false\n");
  const Writes moved{{"animation.enabled", "false"}, {"animation.speed", "2"}};
  {
    ConfigService config;
    expect(!dockSettings(config.config()).enabled, "a config file with [shell.animation] did not load");
    expect(!dockSettings(config.config()).showRunning, "an overrides file with [shell.animation] did not load");
    expect(
        std::ranges::contains(config.legacyConfigIssues(), "shell.animation", &andromeda::config::LegacyConfigIssue::path),
        "the config file's [shell.animation] raised no reminder"
    );

    Compositor refusing;
    expect(refusing.batch(config) == moved, "the overrides values were not sent to the compositor keys");
    expect(readFile(overridesFile).contains("speed = 2"), "the section went before the compositor confirmed it");
    expect(refusing.batch(config, "cannot write the settings file").empty(), "a refusal was answered with a resend");
    expect(readFile(overridesFile).contains("speed = 2"), "a refused move dropped the section");
  }
  {
    ConfigService restarted;
    Compositor accepting;
    expect(accepting.batch(restarted) == moved, "a restart after a refusal did not send the values again");
    accepting.accept();
    expect(accepting.batch(restarted).empty(), "a confirmed move sent again");
    expect(!readFile(overridesFile).contains("animation"), "a confirmed move kept [shell.animation]");
    expect(!dockSettings(restarted.config()).showRunning, "moving the section dropped other overrides");
    expect(accepting.batch(restarted).empty(), "a finished move sent again");
  }
  {
    ConfigService moved;
    Compositor compositor;
    expect(compositor.batch(moved).empty(), "a restart after the move sent again");
  }

  for (const char* section : {"[shell.animation]\nenabled = true\nspeed = 1.0\n", "[shell.animation]\nspeed = nan\n"}) {
    writeFile(overridesFile, section);
    ConfigService config;
    Compositor compositor;
    expect(compositor.batch(config).empty(), "a default or non-finite value was sent to the compositor");
    expect(!readFile(overridesFile).contains("animation"), "a section with nothing to move stayed");
  }

  writeFile(configFile, "[shell.screen_corners]\nenabled = true\n");
  writeFile(overridesFile, "[shell.screen_corners]\nenabled = true\nsize = 500\n\n[dock]\nshow_running = false\n");
  {
    ConfigService config;
    expect(
        std::ranges::contains(
            config.legacyConfigIssues(), "shell.screen_corners", &andromeda::config::LegacyConfigIssue::path
        ),
        "the config file's [shell.screen_corners] raised no reminder"
    );
    Compositor compositor;
    const Writes corners{{"screen_corners.enabled", "true"}, {"screen_corners.size", "100"}};
    expect(compositor.batch(config) == corners, "the screen corner values were not sent, size clamped to 100");
    expect(readFile(overridesFile).contains("screen_corners"), "the section went before the compositor confirmed it");
    compositor.accept();
    expect(compositor.batch(config).empty(), "a confirmed screen corner move sent again");
    expect(!readFile(overridesFile).contains("screen_corners"), "a confirmed move kept [shell.screen_corners]");
    expect(!dockSettings(config.config()).showRunning, "moving the screen corners dropped other overrides");
  }

  writeFile(overridesFile, "[shell.screen_corners]\nenabled = false\nsize = 32\n");
  {
    ConfigService config;
    Compositor compositor;
    expect(compositor.batch(config).empty(), "default screen corner values were sent to the compositor");
    expect(!readFile(overridesFile).contains("screen_corners"), "screen corners with nothing to move stayed");
  }

  removeTree(root);
  if (g_failures != 0) {
    std::println(stderr, "config_animation_move: {} failure(s)", g_failures);
    return 1;
  }
  std::println("config_animation_move: ok");
  return 0;
}
