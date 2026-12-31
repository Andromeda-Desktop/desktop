// An edit another program makes to the overrides file or theme-overrides.toml while a write of the shell is queued
// survives it, and so does the change the shell was writing.

#include "config/config_migrations.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "config/config_types.h"
#include "core/deferred_call.h"
#include "core/timer_manager.h"
#include "protocols/async_file_writer.h"
#include "tests/async_file_wait.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <poll.h>
#include <print>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  int g_failures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "config_hand_edit: FAIL: {}", message);
      ++g_failures;
    }
  }

  // Saves as an editor does: one rename onto the name, or onto what a link there names.
  void save(const std::filesystem::path& path, std::string_view content) {
    const auto target = std::filesystem::weakly_canonical(path);
    std::filesystem::create_directories(target.parent_path());
    const std::filesystem::path temporary = target.string() + ".edit";
    std::ofstream(temporary, std::ios::trunc) << content;
    std::filesystem::rename(temporary, target);
  }

  std::string read(const std::filesystem::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  // Holds the background writer: what is queued while it stands lands only after open().
  class WriterGate {
  public:
    WriterGate() {
      andromeda::runFileOpAsync([opened = m_open.get_future().share()] {
        opened.wait();
        return true;
      });
    }
    void open() { m_open.set_value(); }

  private:
    std::promise<void> m_open;
  };

  // The main loop: watch events, deferred calls and due timers, until `done` holds.
  bool pump(DirectoryWatcher& dirs, const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      pollfd descriptor{.fd = dirs.fd(), .events = POLLIN};
      if (::poll(&descriptor, 1, 5) > 0) {
        dirs.processEvents();
      }
      DeferredCall::drainWakeFd();
      for (const auto& call : DeferredCall::takePending()) {
        call();
      }
      TimerManager::instance().tick();
      if (done()) {
        return true;
      }
    }
    return false;
  }

  std::string overridesText(std::string_view tables) {
    return std::format("config_version = {}\n\n{}", andromeda::config::currentConfigVersion(), tables);
  }

  constexpr std::string_view kBefore = "[shell]\ncorner_radius_scale = 1.5\n\n[wallpaper]\nfill_mode = \"center\"\n";
  // The edit adds a time format and a scale, and drops the fill mode.
  constexpr std::string_view kEdited =
      "[accessibility]\nui_scale = 1.25\n\n[shell]\ncorner_radius_scale = 1.5\ntime_format = \"{:%I:%M}\"\n";

  struct Home {
    std::filesystem::path root;
    std::filesystem::path overrides;
  };

  Home freshHome(const std::filesystem::path& root) {
    removeTree(root);
    const Home home{root, root / "state" / "andromeda" / "shell" / "overrides.toml"};
    save(root / "config" / "andromeda" / "shell" / "config.toml", "");
    save(home.overrides, overridesText(kBefore));
    ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
    ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
    ::setenv("XDG_CONFIG_DIRS", (root / "system").c_str(), 1);
    return home;
  }

  bool editKept(const toml::table& file) {
    return file.at_path("accessibility.ui_scale").value<double>() == 1.25
        && file.at_path("shell.time_format").value<std::string>() == "{:%I:%M}"
        && !file.at_path("wallpaper.fill_mode");
  }

  void editBetweenChangeAndWrite(const std::filesystem::path& root) {
    const Home home = freshHome(root);
    DirectoryWatcher dirs;
    ConfigService config(&dirs);
    expect(waitWritesLanded(), "the startup writes land");

    WriterGate gate;
    expect(config.setOverride({"shell", "lang"}, std::string("de")), "the language is set");
    save(home.overrides, overridesText(kEdited));
    gate.open();

    expect(
        pump(dirs, [&] {
          return localeSettings(config.config()).timeFormat == "{:%I:%M}" && !andromeda::pendingFileText(home.overrides);
        }),
        "the edit is loaded"
    );
    const toml::table file = toml::parse(read(home.overrides));
    expect(editKept(file), "the file keeps the edit");
    expect(file.at_path("shell.lang").value<std::string>() == "de", "the file has the change too");
    expect(localeSettings(config.config()).lang == "de", "the change stays in effect");
  }

  void twoChangesAndOneEdit(const std::filesystem::path& root) {
    const Home home = freshHome(root);
    const std::filesystem::path target = root / "dotfiles" / "overrides.toml";
    std::filesystem::create_directories(target.parent_path());
    std::filesystem::rename(home.overrides, target);
    std::filesystem::create_symlink(target, home.overrides);
    DirectoryWatcher dirs;
    ConfigService config(&dirs);
    expect(waitWritesLanded(), "the startup writes land");

    WriterGate gate;
    expect(config.setOverride({"shell", "lang"}, std::string("de")), "the language is set");
    expect(config.clearOverride({"shell", "corner_radius_scale"}), "the corner scale is cleared");
    save(home.overrides, overridesText(kEdited));
    gate.open();

    expect(
        pump(dirs, [&] {
          return localeSettings(config.config()).timeFormat == "{:%I:%M}" && !andromeda::pendingFileText(home.overrides);
        }),
        "the edit is loaded beside two changes"
    );
    const toml::table file = toml::parse(read(target));
    expect(editKept(file), "the linked file keeps the edit");
    expect(file.at_path("shell.lang").value<std::string>() == "de", "the first change is written");
    expect(!file.at_path("shell.corner_radius_scale"), "the second change is written");
    expect(std::filesystem::is_symlink(home.overrides), "the settings file is still a link");
  }

  void editThatBreaksTheFile(const std::filesystem::path& root) {
    const Home home = freshHome(root);
    DirectoryWatcher dirs;
    ConfigService config(&dirs);
    int reloads = 0;
    config.addReloadCallback(kEverySetting, [&reloads] { ++reloads; }, "hand-edit");
    expect(waitWritesLanded(), "the startup writes land");

    WriterGate gate;
    expect(config.setOverride({"shell", "lang"}, std::string("de")), "the language is set");
    reloads = 0;
    const std::string broken = overridesText("[shell\n");
    save(home.overrides, broken);
    gate.open();

    expect(pump(dirs, [&] { return reloads > 0; }), "the broken file is read");
    expect(waitWritesLanded(), "whatever was queued lands");
    expect(read(home.overrides) == broken, "the broken file stays as the user left it");
    expect(localeSettings(config.config()).lang == "de", "the running config keeps the change");
  }

  void shutdownWithAConflict(const std::filesystem::path& root, bool refusedAlready) {
    const Home home = freshHome(root);
    {
      DirectoryWatcher dirs;
      ConfigService config(&dirs);
      expect(waitWritesLanded(), "the startup writes land");

      WriterGate gate;
      expect(config.setOverride({"shell", "lang"}, std::string("de")), "the language is set");
      save(home.overrides, overridesText(kEdited));
      gate.open();
      if (refusedAlready) {
        expect(waitWritesLanded(), "the writer is done with the change");
      }
    }
    expect(waitWritesLanded(), "the writes of the shutdown land");
    const toml::table file = toml::parse(read(home.overrides));
    expect(editKept(file), "shutdown keeps the edit");
    expect(file.at_path("shell.lang").value<std::string>() == "de", "shutdown writes the change");
    // What the gone service posted does nothing.
    for (const auto& call : DeferredCall::takePending()) {
      call();
    }
  }

  constexpr std::string_view kThemeBefore = "[values]\n\"corner.window\" = 9\n\"font.ui\" = \"Inter\"\n";
  // The edit adds a dock icon size and drops the font.
  constexpr std::string_view kThemeEdited = "[values]\n\"corner.window\" = 9\n\"dock.icon\" = 40\n";

  const std::vector<std::string> kWindowCorner{std::string(ConfigService::kThemeOverridesRoot), "corner.window"};
  const std::vector<std::string> kDockIcon{std::string(ConfigService::kThemeOverridesRoot), "dock.icon"};

  bool themeKeptBoth(const toml::table& file) {
    const auto* values = file["values"].as_table();
    return values != nullptr && (*values)["corner.window"].value<std::int64_t>() == 12
        && (*values)["dock.icon"].value<std::int64_t>() == 40 && !values->contains("font.ui");
  }

  void themeEditBetweenChangeAndWrite(const std::filesystem::path& root) {
    const Home home = freshHome(root);
    const auto theme = root / "config" / "andromeda" / "theme-overrides.toml";
    save(theme, kThemeBefore);
    DirectoryWatcher dirs;
    ConfigService config(&dirs);
    const auto alive = std::make_shared<int>(0);
    int failures = 0;
    config.addSaveFailedCallback(alive, [&failures] { ++failures; });
    expect(waitWritesLanded(), "the startup writes land");

    WriterGate gate;
    expect(config.setOverride(kWindowCorner, std::int64_t{12}), "the window corner is set");
    save(theme, kThemeEdited);
    gate.open();

    expect(
        pump(dirs, [&] { return config.hasOverride(kDockIcon) && !andromeda::pendingFileText(theme); }),
        "the theme edit is loaded"
    );
    expect(themeKeptBoth(toml::parse(read(theme))), "the theme file keeps the edit and the change");
    expect(config.hasOverride(kWindowCorner), "the theme change stays in effect");
    expect(failures == 0, "a refused write is not a failed save");
  }

  void shutdownWithAThemeConflict(const std::filesystem::path& root, bool refusedAlready) {
    const Home home = freshHome(root);
    const auto theme = root / "config" / "andromeda" / "theme-overrides.toml";
    save(theme, kThemeBefore);
    {
      DirectoryWatcher dirs;
      ConfigService config(&dirs);
      expect(waitWritesLanded(), "the startup writes land");

      WriterGate gate;
      expect(config.setOverride(kWindowCorner, std::int64_t{12}), "the window corner is set");
      save(theme, kThemeEdited);
      gate.open();
      if (refusedAlready) {
        expect(waitWritesLanded(), "the writer is done with the theme change");
      }
    }
    expect(waitWritesLanded(), "the theme writes of the shutdown land");
    expect(themeKeptBoth(toml::parse(read(theme))), "shutdown keeps the theme edit and writes the change");
    for (const auto& call : DeferredCall::takePending()) {
      call();
    }
  }

} // namespace

TEST_MAIN(config_hand_edit) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("andromeda-hand-edit-" + std::to_string(::getpid()));

  editBetweenChangeAndWrite(root);
  twoChangesAndOneEdit(root);
  editThatBreaksTheFile(root);
  shutdownWithAConflict(root, false);
  shutdownWithAConflict(root, true);
  themeEditBetweenChangeAndWrite(root);
  shutdownWithAThemeConflict(root, false);
  shutdownWithAThemeConflict(root, true);

  removeTree(root);
  return g_failures == 0 ? 0 : 1;
}
