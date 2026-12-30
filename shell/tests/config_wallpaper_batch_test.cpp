// A wallpaper batch announces its choices once, after the last of them, and so do the changes queued behind a hand
// edit of the settings file.

#include "config/config_service.h"
#include "config/theme_settings.h"
#include "core/files/directory_watcher.h"
#include "core/timer_manager.h"
#include "tests/async_file_wait.h"
#include "wallpaper/wallpaper_choices.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <print>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

  int g_failures = 0;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "config_wallpaper_batch: FAIL: {}", message);
      ++g_failures;
    }
  }

  std::filesystem::path freshHome(std::string_view name, std::string_view overrides) {
    const std::filesystem::path root = std::filesystem::temp_directory_path()
        / ("andromeda-wallpaper-batch-" + std::string(name) + "-" + std::to_string(::getpid()));
    removeTree(root);
    std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
    std::filesystem::create_directories(root / "state" / "andromeda" / "shell");
    std::ofstream(root / "state" / "andromeda" / "shell" / "overrides.toml") << overrides;
    ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
    ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
    ::setenv("ANDROMEDA_DATA_HOME", (root / "data").c_str(), 1);
    return root;
  }

  constexpr std::string_view kFavorites = "[theme]\nmode = \"dark\"\n\n"
                                          "[[wallpaper.favorite]]\npath = \"/tmp/one.png\"\ntheme_mode = \"light\"\n\n"
                                          "[[wallpaper.favorite]]\npath = \"/tmp/two.png\"\ntheme_mode = \"light\"\n\n"
                                          "[[wallpaper.favorite]]\npath = \"/tmp/night.png\"\ntheme_mode = \"dark\"\n";

  void choose(ConfigService& config, const std::string& connector, const std::string& path) {
    WallpaperChoices& choices = wallpaperChoices(config);
    choices.applyWallpaperSelection(connector, path, choices.wallpaperFavorite(path), {});
  }

  // T: a reload callback of the theme. W: the wallpaper callback.
  void record(ConfigService& config, std::string& calls, std::string& shownAtCall) {
    config.addReloadCallback(
        [](const ConfigChangeSet& change) { return change.changed<ThemeConfig>(); }, [&calls] { calls += 'T'; }, "theme"
    );
    WallpaperChoices& choices = wallpaperChoices(config);
    choices.setWallpaperChangeCallback([&choices, &calls, &shownAtCall] {
      calls += 'W';
      shownAtCall = choices.getWallpaperPath("DP-1") + " " + choices.getWallpaperPath("DP-2");
    });
  }

  void favoritesInABatchAnnounceOnce() {
    const std::filesystem::path root = freshHome("once", kFavorites);
    {
      ConfigService config;
      std::string calls;
      std::string shown;
      record(config, calls, shown);
      {
        const WallpaperChoices::Batch batch(wallpaperChoices(config));
        choose(config, "DP-1", "/tmp/one.png");
        choose(config, "DP-2", "/tmp/two.png");
        expect(calls.empty(), "nothing is announced inside the batch");
      }
      expect(calls == "TW", "the reload callbacks, then the wallpaper callback, once each");
      expect(shown == "/tmp/one.png /tmp/two.png", "the callback sees both pictures");
      expect(themeSettings(config.config()).mode == ThemeMode::Light, "the theme of the pictures is loaded");

      calls.clear();
      {
        const WallpaperChoices::Batch batch(wallpaperChoices(config));
        choose(config, "DP-1", "/tmp/night.png");
        choose(config, "DP-2", "/tmp/one.png");
      }
      expect(themeSettings(config.config()).mode == ThemeMode::Light, "the last choice of a batch decides the theme");

      calls.clear();
      try {
        const WallpaperChoices::Batch batch(wallpaperChoices(config));
        choose(config, "DP-1", "/tmp/night.png");
        throw std::runtime_error("left early");
      } catch (const std::runtime_error&) {
      }
      expect(calls == "TW", "a batch left by an exception still announces");
    }
    removeTree(root);
  }

  void queuedChoicesReplayInOneBatch() {
    const std::filesystem::path root = freshHome("queued", "");
    const std::filesystem::path overrides = root / "state" / "andromeda" / "shell" / "overrides.toml";
    {
      DirectoryWatcher dirs;
      ConfigService config(&dirs);
      std::string calls;
      std::string shown;
      record(config, calls, shown);
      expect(waitWritesLanded(), "the startup writes land");

      std::ofstream(overrides) << "[accessibility]\nui_scale = 1.25\n";
      wallpaperChoices(config).setWallpaperPath("DP-1", "/tmp/one.png");
      wallpaperChoices(config).setWallpaperPath("DP-2", "/tmp/two.png");
      expect(calls.empty(), "choices wait for the hand edit");

      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (calls.empty() && std::chrono::steady_clock::now() < deadline) {
        pollfd descriptor{.fd = dirs.fd(), .events = POLLIN};
        if (::poll(&descriptor, 1, 10) > 0) {
          dirs.processEvents();
        }
        TimerManager::instance().tick();
      }
      expect(calls == "W", "both queued choices call the wallpaper callback once");
      expect(shown == "/tmp/one.png /tmp/two.png", "the callback sees both pictures");
    }
    removeTree(root);
  }

} // namespace

TEST_MAIN(config_wallpaper_batch) {
  favoritesInABatchAnnounceOnce();
  queuedChoicesReplayInOneBatch();
  return g_failures == 0 ? 0 : 1;
}
