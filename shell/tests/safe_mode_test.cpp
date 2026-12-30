#include "app/safe_mode.h"
#include "bar/bar_settings.h"
#include "capture/screenshot_settings.h"
#include "config/accessibility_settings.h"
#include "auth/sign_in_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "net/offline_settings.h"
#include "config/safe_layer.h"
#include "config/theme_settings.h"
#include "hooks/hook_settings.h"
#include "idle/idle_settings.h"
#include "lockscreen/lockscreen_settings.h"
#include "scripting/plugins_config.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "protocols/async_file_writer.h"
#include "util/file_utils.h"
#include "wallpaper/wallpaper_choices.h"
#include "widgets/placed_widgets.h"
#include "widgets/plugin_setting_specs.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using safe_mode::Level;
using safe_mode::State;

namespace {

  namespace fs = std::filesystem;

  void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
  }

  std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  void test_decision() {
    const State off;
    TEST_CHECK(safe_mode::decide("", off, 1000.0) == off);
    TEST_CHECK(safe_mode::decide("990\n995\n", off, 1000.0) == off);
    TEST_CHECK(safe_mode::decide("980\n990\n995\n", off, 1000.0) == (State{Level::Safe, 1000.0}));
    // Three in six minutes.
    TEST_CHECK(safe_mode::decide("640\n820\n999\n", off, 1000.0) == off);
    // Of an earlier boot.
    TEST_CHECK(safe_mode::decide("5000\n5001\n5002\n", off, 1000.0) == off);

    // It stays through a compositor restart, however old its crashes are.
    const State safe{Level::Safe, 1000.0};
    TEST_CHECK(safe_mode::decide("980\n990\n995\n", safe, 1001.0) == safe);
    TEST_CHECK(safe_mode::decide("980\n990\n995\n", safe, 9000.0) == safe);
    TEST_CHECK(safe_mode::decide("980\n990\n995\n1010\n", safe, 1011.0) == safe);
    TEST_CHECK(safe_mode::decide("980\n990\n995\n1010\n1020\n", safe, 1021.0) == (State{Level::Bare, 1021.0}));
    TEST_CHECK(safe_mode::decide("1010\n1700\n", safe, 1701.0) == safe);
    const State bare{Level::Bare, 1021.0};
    TEST_CHECK(safe_mode::decide("1030\n1040\n1050\n1060\n", bare, 1061.0) == bare);

    TEST_CHECK(safe_mode::parseState(safe_mode::stateText(safe), 1001.0) == safe);
    TEST_CHECK(safe_mode::parseState(safe_mode::stateText(bare), 1100.0) == bare);
    TEST_CHECK(safe_mode::parseState("safe 5000\n", 1000.0) == off);
    TEST_CHECK(safe_mode::parseState("", 1000.0) == off);
    TEST_CHECK(safe_mode::parseState("safe", 1000.0) == off);
    TEST_CHECK(safe_mode::parseState("full 10\n", 1000.0) == off);
  }

  constexpr const char* kUser = R"([shell]
lang = "ne"
offline_mode = true
avatar_path = "/nowhere/me.png"

[shell.screenshot]
pipe_to_command = true
pipe_command = "false"
annotate = true

[accessibility]
text_scale = 1.4
high_contrast = true

[lockscreen]
lock_before_suspend = false

[idle.behavior.lock]
action = "lock"
timeout = 77
resume_command = "false"

[idle.behavior.mine]
action = "command"
command = "false"
timeout = 5

[hooks]
started = ["false"]

[theme]
mode = "dark"

[dock]
enabled = true

[bar.mine]
position = "bottom"
islands = false
start = ["weather"]

[plugins]
enabled = ["me/weather-map", "me/translate"]

[plugin_settings."me/translate"]
to = "ne"

[wallpaper.default]
path = "/nowhere/broken.png"

[desktop_widgets]
enabled = true
)";

  void enter(Level level) {
    safe_layer::set({
        .apply = [level](const toml::table& user) { return safe_mode::settings(user, level); },
        .hidden = [level](const toml::table& table) { return safe_mode::hidden(table, level); },
        .scratch = {},
    });
  }

  void test_settings(const fs::path& home) {
    const fs::path file = home / "config" / "andromeda" / "shell" / "config.toml";
    write(file, kUser);
    {
      enter(Level::Safe);
      ConfigService service;
      const Config& config = service.config();
      // What reading, privacy and locking need, and what cannot crash it.
      TEST_CHECK(localeSettings(config).lang == "ne");
      TEST_CHECK(offlineMode(config));
      TEST_CHECK(accessibilitySettings(config).textScale > 1.39F);
      TEST_CHECK(accessibilitySettings(config).highContrast);
      TEST_CHECK(!lockscreenSettings(config).lockBeforeSuspend);
      TEST_CHECK(themeSettings(config).mode == ThemeMode::Dark);
      TEST_CHECK(screenshotSettings(config).annotate);
      // The lock after some time goes on; the user's own command does not run.
      const auto& behaviors = idleSettings(config).behaviors;
      TEST_CHECK(behaviors.size() == 1);
      TEST_CHECK(behaviors.front().action == "lock");
      TEST_CHECK(behaviors.front().timeoutSeconds == 77.0);
      TEST_CHECK(behaviors.front().resumeCommand.empty());
      // Left out.
      TEST_CHECK(config.features.get<PluginsConfig>().enabled.empty());
      TEST_CHECK(config.features.get<settings::PluginSettings>().byPlugin.empty());
      TEST_CHECK(!config.features.get<DesktopWidgetsConfig>().enabled);
      TEST_CHECK(signInSettings(config).avatarPath.empty());
      TEST_CHECK(!screenshotSettings(config).pipeToCommand);
      TEST_CHECK(wallpaperChoices(service).getDefaultWallpaperPath().ends_with("andromeda-wallpaper.png"));
      for (const auto& commands : hooksSettings(config).commands) {
        TEST_CHECK(commands.empty());
      }
      // The layout stays, its lanes are the built-in ones.
      TEST_CHECK(bars(config).size() == 1);
      TEST_CHECK(!bars(config).front().islands);
      TEST_CHECK(bars(config).front().position == "bottom");
      TEST_CHECK(bars(config).front().endWidgets.back() == "show_desktop");

      // A setting that is out of effect cannot be written over; one in effect can.
      TEST_CHECK(!service.setOverride({"bar", "default", "position"}, std::string("top")));
      TEST_CHECK(!service.lastMutationError().empty());
      TEST_CHECK(service.setOverride({"shell", "time_format"}, std::string("{:%H}")));
      TEST_CHECK(localeSettings(service.config()).timeFormat == "{:%H}");
      // A switch of the card.
      TEST_CHECK(service.savedPlugins().size() == 2);
      scripting::setPluginEnabled(service, "me/translate", false);
      TEST_CHECK(service.config().features.get<PluginsConfig>().enabled.empty());
      TEST_CHECK(service.savedPlugins() == std::vector<std::string>{"me/weather-map"});
    }
    {
      enter(Level::Bare);
      const ConfigService service;
      TEST_CHECK(localeSettings(service.config()).lang == "ne");
      TEST_CHECK(themeSettings(service.config()).mode == ThemeMode::Dark);
      TEST_CHECK(!lockscreenSettings(service.config()).lockBeforeSuspend);
      TEST_CHECK(!screenshotSettings(service.config()).annotate);
      TEST_CHECK(service.config().features.get<PluginsConfig>().enabled.empty());
      TEST_CHECK(bars(service.config()).front().position == "bottom");
    }
    // Back: everything is there, with the one switch.
    safe_layer::set({});
    const ConfigService service;
    TEST_CHECK(service.config().features.get<PluginsConfig>().enabled == std::vector<std::string>{"me/weather-map"});
    TEST_CHECK(bars(service.config()).front().name == "mine");
    TEST_CHECK(screenshotSettings(service.config()).annotate);
    TEST_CHECK(signInSettings(service.config()).avatarPath == "/nowhere/me.png");
    TEST_CHECK(service.config().features.get<DesktopWidgetsConfig>().enabled);
    TEST_CHECK(read(file) == kUser);
  }

  void test_layouts() {
    TEST_CHECK(safe_mode::layoutOf({}) == "andromeda");
    TEST_CHECK(safe_mode::layoutOf(toml::parse("[dock]\nenabled = false")) == "tiling");
    TEST_CHECK(safe_mode::layoutOf(toml::parse("[bar.a]\nislands = false")) == "macos");
    TEST_CHECK(safe_mode::layoutOf(toml::parse("[bar.a]\nislands = false\nposition = 'bottom'")) == "windows");
    TEST_CHECK(
        safe_mode::layoutOf(toml::parse("[bar]\norder = ['b']\n[bar.a]\nislands = false\n[bar.b]\nislands = true"))
        == "andromeda"
    );
    // Wrong types are what a hand-written file can hold.
    TEST_CHECK(safe_mode::layoutOf(toml::parse("bar = 3\ndock = 'x'")) == "andromeda");
  }

  void test_names(const fs::path& home) {
    TEST_CHECK(safe_mode::pluginName("me/weather-map") == "Weather map");
    write(
        home / "state" / "andromeda" / "shell" / "plugins" / "materialized" / "mine" / "translate" / "plugin.toml",
        "not toml ["
    );
    TEST_CHECK(safe_mode::pluginName("me/translate") == "Translate");
  }

  // The start as the unit makes it: the files in the runtime directory decide, and saved histories are set aside.
  void test_begin(const fs::path& home) {
    const fs::path runtime = home / "run";
    fs::create_directories(runtime);
    safe_mode::begin();
    TEST_CHECK(!safe_mode::active());
    TEST_CHECK(FileUtils::stateDir() == FileUtils::userStateDir());
    timespec now{};
    clock_gettime(CLOCK_BOOTTIME, &now);
    // A machine that booted a second ago has no three crashes to count back.
    const std::string at = std::format("{}\n", static_cast<double>(now.tv_sec));
    write(safe_mode::crashFile(), at + at + at);
    // A settings file that never ends stops whoever reads it.
    const fs::path endless = fs::path(FileUtils::userStateDir()) / "overrides.toml";
    // A pending save would answer for the file, and replace it.
    while (andromeda::pendingFileText(endless).has_value()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    fs::remove(endless);
    TEST_CHECK(::mkfifo(endless.c_str(), 0600) == 0);
    safe_mode::begin();
    TEST_CHECK(safe_mode::level() == Level::Safe);
    TEST_CHECK(fs::exists(safe_mode::stateFile()));
    TEST_CHECK(FileUtils::stateDir().starts_with(runtime.string()));
    TEST_CHECK(!safe_layer::layer().scratch.empty());
    const ConfigService service;
    TEST_CHECK(localeSettings(service.config()).lang.empty());
    TEST_CHECK(!service.shouldRunSetupWizard());
    fs::remove(endless);
    safe_mode::forget();
    TEST_CHECK(!fs::exists(safe_mode::stateFile()));
    TEST_CHECK(!fs::exists(safe_mode::crashFile()));
  }

} // namespace

TEST_MAIN(safe_mode) {
  std::string dir = "/tmp/safe-mode-test-XXXXXX";
  TEST_CHECK(::mkdtemp(dir.data()) != nullptr);
  const fs::path home = dir;
  setenv("HOME", home.c_str(), 1);
  setenv("XDG_CONFIG_HOME", (home / "config").c_str(), 1);
  setenv("XDG_STATE_HOME", (home / "state").c_str(), 1);
  setenv("XDG_DATA_HOME", (home / "data").c_str(), 1);
  setenv("XDG_RUNTIME_DIR", (home / "run").c_str(), 1);
  setenv("XDG_CONFIG_DIRS", (home / "etc").c_str(), 1);
  for (const char* name :
       {"ANDROMEDA_CONFIG_HOME", "NOCTALIA_CONFIG_HOME", "ANDROMEDA_STATE_HOME", "NOCTALIA_STATE_HOME",
        "ANDROMEDA_DATA_HOME", "NOCTALIA_DATA_HOME", "ANDROMEDA_SETUP_DIR"}) {
    unsetenv(name);
  }
  test_decision();
  test_layouts();
  test_settings(home);
  test_names(home);
  test_begin(home);
  std::error_code ec;
  fs::remove_all(home, ec);
  return 0;
}
