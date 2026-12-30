#include "config/config_service.h"
#include "config/config_types.h"
#include "config/theme_settings.h"
#include "async_file_wait.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_settings.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

  int g_failures = 0;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "config_wallpaper_precedence_test: FAIL: {}", message);
      ++g_failures;
    }
  }

  // Check that wallpaper setting from config.toml isn't dropped when state/overrides.toml
  // is written for the first time.
  void checkConfigSurvivesFirstSidecarWrite() {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("noctalia-wallpaper-config-file-" + std::to_string(::getpid()));
    removeTree(root);
    std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
    std::filesystem::create_directories(root / "state" / "andromeda" / "shell");
    std::filesystem::create_directories(root / "data");
    ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
    ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
    ::setenv("ANDROMEDA_DATA_HOME", (root / "data").c_str(), 1);

    {
      std::ofstream out(root / "config" / "andromeda" / "shell" / "config.toml", std::ios::trunc);
      out << "[wallpaper]\nenabled = true\n\n[wallpaper.default]\npath = \"/tmp/from-config.png\"\n";
    }
    const auto sidecar = root / "state" / "andromeda" / "shell" / "overrides.toml";
    expect(!std::filesystem::exists(sidecar), "state dir should start without overrides.toml");

    ConfigService config;
    expect(
        wallpaperChoices(config).getDefaultWallpaperPath() == "/tmp/from-config.png",
        "path was not read from config.toml"
    );

    expect(config.setOverride({"accessibility", "ui_scale"}, 1.25), "setOverride failed");
    expect(waitFileWritten(sidecar) && std::filesystem::exists(sidecar), "setOverride did not create overrides.toml");

    expect(
        wallpaperChoices(config).getDefaultWallpaperPath() == "/tmp/from-config.png",
        "config.toml path was dropped by the first sidecar write"
    );

    ::unsetenv("ANDROMEDA_CONFIG_HOME");
    ::unsetenv("ANDROMEDA_STATE_HOME");
    ::unsetenv("ANDROMEDA_DATA_HOME");
    removeTree(root);
  }

  // State settings loads last, so it should outranks config.toml
  void checkSidecarPathOutranksConfigFilePath() {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("noctalia-wallpaper-sidecar-" + std::to_string(::getpid()));
    removeTree(root);
    std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
    std::filesystem::create_directories(root / "state" / "andromeda" / "shell");
    std::filesystem::create_directories(root / "data");
    ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
    ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
    ::setenv("ANDROMEDA_DATA_HOME", (root / "data").c_str(), 1);

    {
      std::ofstream out(root / "config" / "andromeda" / "shell" / "config.toml", std::ios::trunc);
      out << "[wallpaper]\nenabled = true\n\n[wallpaper.default]\npath = \"/tmp/from-config.png\"\n";
    }
    ConfigService config;
    wallpaperChoices(config).setWallpaperPath(std::nullopt, "/tmp/picked.png");
    expect(
        wallpaperChoices(config).getDefaultWallpaperPath() == "/tmp/picked.png", "sidecar path did not win once set"
    );

    config.forceReload();
    expect(
        wallpaperChoices(config).getDefaultWallpaperPath() == "/tmp/picked.png", "sidecar path did not survive a reload"
    );

    wallpaperChoices(config).setWallpaperPath("DP-9", "/tmp/dp9.png");
    config.forceReload();
    expect(
        wallpaperChoices(config).getWallpaperPath("DP-9") == "/tmp/dp9.png", "per-monitor path did not survive a reload"
    );
    expect(
        wallpaperChoices(config).getWallpaperPath("DP-8") == "/tmp/picked.png",
        "unconfigured monitor did not fall back to default"
    );
    expect(waitFileWritten(root / "state" / "andromeda" / "shell" / "overrides.toml"), "overrides.toml write did not finish");

    ::unsetenv("ANDROMEDA_CONFIG_HOME");
    ::unsetenv("ANDROMEDA_STATE_HOME");
    ::unsetenv("ANDROMEDA_DATA_HOME");
    removeTree(root);
  }

  // Path fields document that ~ and $VARS expand on read (see field.h
  // pathStringField). Regression guard: wallpaper.directory must expand $VARS.
  void checkDirectoryExpandsEnvVars() {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("noctalia-wallpaper-envvar-" + std::to_string(::getpid()));
    removeTree(root);
    std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
    std::filesystem::create_directories(root / "state" / "andromeda" / "shell");
    std::filesystem::create_directories(root / "data");
    ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
    ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
    ::setenv("ANDROMEDA_DATA_HOME", (root / "data").c_str(), 1);
    ::setenv("ANDROMEDA_WP_TEST", "/tmp/wp-root", 1);

    {
      std::ofstream out(root / "config" / "andromeda" / "shell" / "config.toml", std::ios::trunc);
      out << "[wallpaper]\nenabled = true\ndirectory = \"$ANDROMEDA_WP_TEST/pics\"\n";
    }

    ConfigService config;
    expect(
        wallpaperSettings(config.config()).directory == "/tmp/wp-root/pics",
        "wallpaper.directory did not expand $ANDROMEDA_WP_TEST"
    );

    ::unsetenv("ANDROMEDA_WP_TEST");
    ::unsetenv("ANDROMEDA_CONFIG_HOME");
    ::unsetenv("ANDROMEDA_STATE_HOME");
    ::unsetenv("ANDROMEDA_DATA_HOME");
    removeTree(root);
  }

  // A favorite starred without a preset must not touch the global theme mode when applied;
  // one with an explicit theme_mode must restore it.
  void checkFavoriteThemeModeOverride() {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("noctalia-wallpaper-favorite-" + std::to_string(::getpid()));
    removeTree(root);
    std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
    std::filesystem::create_directories(root / "state" / "andromeda" / "shell");
    std::filesystem::create_directories(root / "data");
    ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
    ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
    ::setenv("ANDROMEDA_DATA_HOME", (root / "data").c_str(), 1);

    {
      std::ofstream out(root / "state" / "andromeda" / "shell" / "overrides.toml", std::ios::trunc);
      out << "[theme]\nmode = \"dark\"\n\n"
             "[[wallpaper.favorite]]\npath = \"/tmp/explicit.png\"\ntheme_mode = \"light\"\n";
    }
    ConfigService config;
    expect(themeSettings(config.config()).mode == ThemeMode::Dark, "global theme mode was not read");

    wallpaperChoices(config).addWallpaperFavorite("/tmp/bookmark.png");
    config.forceReload();
    const WallpaperFavorite* bookmark = wallpaperChoices(config).wallpaperFavorite("/tmp/bookmark.png");
    expect(bookmark != nullptr && !bookmark->themeMode.has_value(), "path-only favorite gained a theme mode");

    wallpaperChoices(config).applyWallpaperSelection(std::nullopt, "/tmp/bookmark.png", bookmark, {});
    expect(themeSettings(config.config()).mode == ThemeMode::Dark, "path-only favorite changed the global theme mode");

    wallpaperChoices(config).applyWallpaperSelection(
        std::nullopt, "/tmp/explicit.png", wallpaperChoices(config).wallpaperFavorite("/tmp/explicit.png"), {}
    );
    expect(themeSettings(config.config()).mode == ThemeMode::Light, "favorite theme_mode was not applied");
    expect(waitFileWritten(root / "state" / "andromeda" / "shell" / "overrides.toml"), "overrides.toml write did not finish");

    ::unsetenv("ANDROMEDA_CONFIG_HOME");
    ::unsetenv("ANDROMEDA_STATE_HOME");
    ::unsetenv("ANDROMEDA_DATA_HOME");
    removeTree(root);
  }

  // A first load that fails on a broken config.toml keeps the pictures the overrides file gave.
  void checkPicturesSurviveFailedFirstLoad() {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("noctalia-wallpaper-failed-load-" + std::to_string(::getpid()));
    removeTree(root);
    std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
    std::filesystem::create_directories(root / "state" / "andromeda" / "shell");
    std::filesystem::create_directories(root / "data");
    ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
    ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
    ::setenv("ANDROMEDA_DATA_HOME", (root / "data").c_str(), 1);
    const auto sidecar = root / "state" / "andromeda" / "shell" / "overrides.toml";

    // Before the setup is complete the bundled picture stands in for a missing one.
    std::ofstream(root / "state" / "andromeda" / "shell" / ".setup-complete") << "";
    std::ofstream(root / "config" / "andromeda" / "shell" / "config.toml") << "[wallpaper\n";
    std::ofstream(sidecar) << "[wallpaper.default]\npath = \"/tmp/chosen.png\"\n\n"
                              "[wallpaper.monitors.DP-1]\npath = \"/tmp/dp1.png\"\n";
    {
      ConfigService config;
      expect(
          wallpaperChoices(config).getDefaultWallpaperPath() == "/tmp/chosen.png",
          "a failed first load dropped the chosen picture"
      );
      expect(
          wallpaperChoices(config).getWallpaperPath("DP-1") == "/tmp/dp1.png",
          "a failed first load dropped a monitor's picture"
      );
    }

    expect(waitWritesLanded(), "writes did not finish");
    std::ofstream(sidecar) << "[wallpaper.default\n";
    {
      ConfigService config;
      expect(wallpaperChoices(config).getDefaultWallpaperPath().empty(), "a broken overrides file gave a picture");
      expect(wallpaperChoices(config).monitorWallpaperPaths().empty(), "a broken overrides file gave monitor pictures");
    }

    ::unsetenv("ANDROMEDA_CONFIG_HOME");
    ::unsetenv("ANDROMEDA_STATE_HOME");
    ::unsetenv("ANDROMEDA_DATA_HOME");
    removeTree(root);
  }

  // A fresh profile shows the bundled picture until setup is complete, also with the wizard turned off.
  void checkBundledPictureWithoutWizard() {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("noctalia-wallpaper-no-wizard-" + std::to_string(::getpid()));
    removeTree(root);
    const auto state = root / "state" / "andromeda" / "shell";
    std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
    std::filesystem::create_directories(state);
    std::filesystem::create_directories(root / "data");
    ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
    ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
    ::setenv("ANDROMEDA_DATA_HOME", (root / "data").c_str(), 1);
    std::ofstream(root / "config" / "andromeda" / "shell" / "config.toml") << "[shell]\nsetup_wizard_enabled = false\n";

    {
      ConfigService config;
      expect(!config.shouldRunSetupWizard(), "the wizard runs although it is turned off");
      expect(
          wallpaperChoices(config).getWallpaperPath("DP-1").ends_with("andromeda-wallpaper.png"),
          "a fresh profile without the wizard has no picture"
      );
      std::ofstream(state / ".setup-complete") << "";
      expect(wallpaperChoices(config).getWallpaperPath("DP-1").empty(), "the bundled picture outlived the setup");
    }

    ::unsetenv("ANDROMEDA_CONFIG_HOME");
    ::unsetenv("ANDROMEDA_STATE_HOME");
    ::unsetenv("ANDROMEDA_DATA_HOME");
    removeTree(root);
  }

} // namespace

TEST_MAIN(config_wallpaper_precedence) {
  checkBundledPictureWithoutWizard();
  checkPicturesSurviveFailedFirstLoad();
  checkConfigSurvivesFirstSidecarWrite();
  checkSidecarPathOutranksConfigFilePath();
  checkDirectoryExpandsEnvVars();
  checkFavoriteThemeModeOverride();

  if (g_failures == 0) {
    std::println("config_wallpaper_precedence_test: all checks passed");
  }
  return g_failures == 0 ? 0 : 1;
}
