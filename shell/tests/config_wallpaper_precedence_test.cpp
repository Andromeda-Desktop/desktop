#include "config/config_service.h"
#include "config/config_types.h"
#include "config/theme_settings.h"
#include "async_file_wait.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_settings.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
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
      expect(
          wallpaperChoices(config).getDefaultWallpaperPath().ends_with("andromeda-wallpaper.png"),
          "a broken overrides file left the desktop without the bundled picture"
      );
      expect(wallpaperChoices(config).monitorWallpaperPaths().empty(), "a broken overrides file gave monitor pictures");
    }

    ::unsetenv("ANDROMEDA_CONFIG_HOME");
    ::unsetenv("ANDROMEDA_STATE_HOME");
    ::unsetenv("ANDROMEDA_DATA_HOME");
    removeTree(root);
  }

  // The bundled picture shows as long as nothing is chosen, whatever became of the setup; a choice of any kind stays.
  void checkBundledPictureUntilAChoice() {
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
    const auto configFile = root / "config" / "andromeda" / "shell" / "config.toml";
    const auto bundledEverywhere = [](const ConfigService& config) {
      const WallpaperChoices& choices = wallpaperChoices(config);
      return std::ranges::all_of(
          std::array{
              choices.getWallpaperPath("DP-1"), choices.getDefaultWallpaperPath(), choices.getPaletteWallpaperPath(),
              choices.getGreeterSyncWallpaperPath()
          },
          [](const std::string& path) { return path.ends_with("andromeda-wallpaper.png"); }
      );
    };

    std::ofstream(configFile) << "[shell]\nsetup_wizard_enabled = false\n";
    {
      ConfigService config;
      expect(!config.shouldRunSetupWizard(), "the wizard runs although it is turned off");
      expect(bundledEverywhere(config), "a fresh profile without the wizard has no picture");
      config.markSetupWizardCompleted();
      expect(bundledEverywhere(config), "the end of the setup took the bundled picture away");
    }
    expect(waitWritesLanded(), "writes did not finish");
    expect(std::filesystem::exists(state / ".setup-complete"), "the end of the setup is not recorded");
    const auto sidecar = state / "overrides.toml";
    const auto textOf = [](const std::filesystem::path& path) {
      std::ifstream in(path);
      return std::string(std::istreambuf_iterator<char>(in), {});
    };
    expect(textOf(sidecar).contains("andromeda-wallpaper.png"), "the picture the setup showed as chosen is not saved");

    std::filesystem::remove(sidecar);
    expect(bundledEverywhere(ConfigService()), "a finished setup without a choice has no picture");
    expect(waitWritesLanded(), "writes did not finish");
    expect(!std::filesystem::exists(sidecar), "the stand-in was saved as a choice");

    std::filesystem::remove(state / ".setup-complete");
    const std::string broken = "[wallpaper.default\n";
    std::ofstream(sidecar) << broken;
    {
      ConfigService config;
      expect(bundledEverywhere(config), "an unreadable overrides file left no picture");
      config.markSetupWizardCompleted();
    }
    expect(waitWritesLanded(), "writes did not finish");
    expect(textOf(sidecar) == broken, "the end of the setup overwrote an overrides file that cannot be read");
    std::filesystem::remove(sidecar);

    std::ofstream(configFile) << "[wallpaper.default]\npath = \"\"\n";
    expect(bundledEverywhere(ConfigService()), "an empty path took the bundled picture away");

    std::ofstream(configFile) << "[wallpaper.default]\npath = \"color:#102030\"\n";
    expect(wallpaperChoices(ConfigService()).getWallpaperPath("DP-1") == "color:#102030", "a plain color was replaced");

    std::ofstream(configFile) << "[wallpaper.monitors.DP-1]\npath = \"/tmp/dp1.png\"\n";
    {
      const ConfigService config;
      expect(wallpaperChoices(config).getWallpaperPath("DP-1") == "/tmp/dp1.png", "a screen's own picture was replaced");
      expect(wallpaperChoices(config).getGreeterSyncWallpaperPath() == "/tmp/dp1.png", "the greeter lost the chosen picture");
    }

    ::unsetenv("ANDROMEDA_CONFIG_HOME");
    ::unsetenv("ANDROMEDA_STATE_HOME");
    ::unsetenv("ANDROMEDA_DATA_HOME");
    removeTree(root);
  }

} // namespace

TEST_MAIN(config_wallpaper_precedence) {
  checkBundledPictureUntilAChoice();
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
