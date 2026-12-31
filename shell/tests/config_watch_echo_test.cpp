// The overrides watcher skips only the echo of the shell's own write. An external edit that lands in
// the same inotify batch as that echo, or after an echo that never arrived, must still reload.

#include "config/config_service.h"
#include "config/theme_settings.h"
#include "protocols/async_file_writer.h"
#include "core/timer_manager.h"
#include "scripting/plugins_config.h"
#include "tests/async_file_wait.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_settings.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <poll.h>
#include <print>
#include <string>
#include <unistd.h>

namespace {

  int g_failures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "config_watch_echo: FAIL: {}", message);
      ++g_failures;
    }
  }

  void writeFile(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    out << content;
  }

  // One rename event, as editors save: a truncate-then-write edit spreads over batches.
  void writeFileAtomic(const std::filesystem::path& path, std::string_view content) {
    const auto temp = path.string() + ".tmp";
    writeFile(temp, content);
    std::filesystem::rename(temp, path);
  }

  std::filesystem::path findOverrides(const std::filesystem::path& stateRoot) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(stateRoot)) {
      if (entry.path().filename() == "overrides.toml") {
        return entry.path();
      }
    }
    return {};
  }

  bool waitFor(DirectoryWatcher& dirs, const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
      pollfd descriptor{.fd = dirs.fd(), .events = POLLIN};
      if (::poll(&descriptor, 1, 10) > 0) {
        dirs.processEvents();
      }
      TimerManager::instance().tick();
      if (done()) {
        return true;
      }
    }
    return false;
  }

  bool enabled(const ConfigService& config, std::string_view id) {
    return std::ranges::contains(config.config().features.get<PluginsConfig>().enabled, id);
  }

  // Reads the queued events without delivering them: the config never sees them.
  void drainWatch(DirectoryWatcher& dirs) {
    std::array<char, 4096> buffer{};
    while (true) {
      pollfd descriptor{.fd = dirs.fd(), .events = POLLIN};
      if (::poll(&descriptor, 1, 50) <= 0 || ::read(dirs.fd(), buffer.data(), buffer.size()) <= 0) {
        return;
      }
    }
  }

  // A desktop set up in Settings alone has no config.toml: a damaged overrides.toml keeps the last good settings.
  void damagedOverridesKeepTheLastGoodSettings() {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("noctalia-watch-damaged-" + std::to_string(::getpid()));
    removeTree(root);
    ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
    ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
    const std::filesystem::path overrides = root / "state" / "andromeda" / "shell" / "overrides.toml";
    const std::string good = "[plugins]\nenabled = [\"me/own\"]\n[wallpaper.default]\npath = \"/pictures/own.png\"\n";
    writeFile(overrides, good);

    DirectoryWatcher dirs;
    ConfigService config(&dirs);
    int reloads = 0;
    config.addReloadCallback(kEverySetting, [&reloads] { ++reloads; }, "echo-test");
    const auto kept = [&] {
      return enabled(config, "me/own") && wallpaperChoices(config).getDefaultWallpaperPath() == "/pictures/own.png";
    };
    expect(waitWritesLanded(), "the stamped overrides file lands");
    expect(kept(), "the overrides file alone is loaded");

    writeFileAtomic(overrides, good + "[bar\n");
    expect(waitFor(dirs, [&] { return reloads == 1; }), "a damaged overrides file is read");
    expect(kept(), "the last good settings stay while the overrides file is damaged");

    std::filesystem::remove(overrides);
    expect(waitFor(dirs, [&] { return reloads == 2; }), "the removed overrides file is noticed");
    expect(!enabled(config, "me/own"), "the settings of a removed overrides file are gone");
    removeTree(root);
  }

} // namespace

TEST_MAIN(config_watch_echo) {
  damagedOverridesKeepTheLastGoodSettings();

  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("noctalia-watch-echo-" + std::to_string(::getpid()));
  removeTree(root);
  writeFile(root / "config" / "andromeda" / "shell" / "config.toml", "[shell]\n");
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);

  DirectoryWatcher dirs;
  ConfigService config(&dirs);
  expect(dirs.fd() >= 0, "inotify watch is set up");

  // Setters write on the background writer: the file lands after they return. The wait leaves the echo queued.
  std::filesystem::path overrides;
  const auto landed = [&] {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
      overrides = findOverrides(root / "state");
      if (!overrides.empty() && !andromeda::pendingFileText(overrides).has_value()) {
        return true;
      }
      ::poll(nullptr, 0, 5);
    }
    return false;
  };

  // External edit in the same batch as the echo of a setter write.
  scripting::setPluginEnabled(config, "me/own", true);
  expect(landed(), "setter wrote overrides.toml");
  writeFileAtomic(overrides, "[plugins]\nenabled = [\"ext/same-batch\"]\n");
  expect(waitFor(dirs, [&] { return enabled(config, "ext/same-batch"); }), "same-batch external edit reloads");

  // External edit after a setter write whose echo never reaches the watcher.
  scripting::setPluginEnabled(config, "me/second", true);
  expect(landed(), "second setter wrote overrides.toml");
  drainWatch(dirs);
  writeFileAtomic(overrides, "[plugins]\nenabled = [\"ext/after-lost-echo\"]\n");
  expect(
      waitFor(dirs, [&] { return enabled(config, "ext/after-lost-echo"); }), "external edit after a lost echo reloads"
  );

  // External edit back to the exact text of the shell's last write, after another edit was loaded.
  config.setOverride({"wallpaper", "fill_mode"}, std::string("stretch"));
  const auto fill = [&] { return wallpaperSettings(config.config()).fillMode; };
  std::string ownWrite;
  waitFor(dirs, [&] {
    std::ifstream in(overrides);
    ownWrite.assign(std::istreambuf_iterator<char>(in), {});
    return ownWrite.contains("stretch");
  });
  waitFor(dirs, [] { return false; });
  std::string edited = ownWrite;
  edited.replace(edited.find("stretch"), 7, "center");
  writeFileAtomic(overrides, edited);
  expect(waitFor(dirs, [&] { return fill() == WallpaperFillMode::Center; }), "external fill edit reloads");
  writeFileAtomic(overrides, ownWrite);
  expect(
      waitFor(dirs, [&] { return fill() == WallpaperFillMode::Stretch; }),
      "external edit restoring the last written text reloads"
  );

  // An import swaps the `current` link; an undo swaps it back.
  const std::filesystem::path setups = root / "state" / "andromeda" / "setups";
  const auto use = [&](const char* number) {
    std::filesystem::create_directory_symlink(number, setups / "next");
    std::filesystem::rename(setups / "next", setups / "current");
  };
  const auto onStartup = [&] { return wallpaperSettings(config.config()).transitionOnStartup; };
  writeFile(setups / "1" / "shell.toml", "drop = []\n[settings.wallpaper]\ntransition_on_startup = true\n");
  writeFile(setups / "2" / "shell.toml", "drop = []\n");
  use("1");
  expect(waitFor(dirs, onStartup), "an import applies while the shell runs");
  use("2");
  expect(waitFor(dirs, [&] { return !onStartup(); }), "an undo applies while the shell runs");

  // The compositor may tell of the imported scheme before the shell reads the new files.
  const auto mode = [&] { return shellThemeMode(themeSettings(config.config())); };
  const auto overridesText = [&] {
    std::ifstream in(overrides);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const ThemeMode imported = mode() == ThemeMode::Light ? ThemeMode::Dark : ThemeMode::Light;
  const std::string name = imported == ThemeMode::Light ? "light" : "dark";
  writeFile(setups / "3" / "shell.toml", "drop = []\n[settings.theme]\nmode = \"" + name + "\"\n");
  const std::string own = overridesText();
  use("3");
  config.adoptThemeMode(imported);
  expect(waitFor(dirs, [&] { return mode() == imported; }), "an imported mode applies");
  waitFor(dirs, [] { return false; });
  expect(landed() && overridesText() == own, "an imported mode is not saved as the user's own");

  writeFile(setups / "4" / "shell.toml", "drop = []\n[settings.theme]\nmode = \"auto\"\n");
  use("4");
  config.adoptThemeMode(imported == ThemeMode::Light ? ThemeMode::Dark : ThemeMode::Light);
  expect(waitFor(dirs, [&] { return mode() == ThemeMode::Auto; }), "an imported automatic mode applies");
  waitFor(dirs, [] { return false; });
  expect(mode() == ThemeMode::Auto && overridesText() == own, "a scheme of the compositor replaced an imported automatic mode");

  removeTree(root);
  return g_failures == 0 ? 0 : 1;
}
