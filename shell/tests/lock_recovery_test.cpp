#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "net/offline_settings.h"
#include "lockscreen/lockscreen_settings.h"
#include "scripting/plugins_config.h"
#include "shell/lockscreen/lock_recovery.h"
#include "shell/osk/osk_settings.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "wallpaper/wallpaper_settings.h"
#include "widgets/placed_widgets.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

using lock_recovery::Look;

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

  void test_crash_count() {
    TEST_CHECK(lock_recovery::recentCrashes("", 1000.0) == 0);
    TEST_CHECK(lock_recovery::recentCrashes("990.10\n995.32\n", 1000.0) == 2);
    // Without a last newline, as a full disk leaves it.
    TEST_CHECK(lock_recovery::recentCrashes("990.10\n995.32", 1000.0) == 2);
    // Too old, or from the future: a file of another boot.
    TEST_CHECK(lock_recovery::recentCrashes("399.9\n400.1\n1000.5\n", 1000.0) == 1);
    TEST_CHECK(lock_recovery::recentCrashes("\nabc\n12x\n-\n999\n", 1000.0) == 1);

    TEST_CHECK(lock_recovery::lookAfter(0) == Look::Full);
    TEST_CHECK(lock_recovery::lookAfter(1) == Look::Full);
    TEST_CHECK(lock_recovery::lookAfter(2) == Look::Plain);
    TEST_CHECK(lock_recovery::lookAfter(3) == Look::Plain);
    TEST_CHECK(lock_recovery::lookAfter(4) == Look::Bare);
    TEST_CHECK(lock_recovery::lookAfter(400) == Look::Bare);
  }

  // What the user has, everywhere a lock screen reads: the plain one must take only the few it names.
  constexpr const char* kUser = R"([shell]
lang = "ne"
time_format = "{:%I:%M %p}"
offline_mode = false

[accessibility]
text_scale = 1.4
ui_scale = 1.25
high_contrast = true

[on_screen_keyboard]
enabled = false

[wallpaper]
enabled = true
fill_color = "#ff0000"

[lockscreen]
enabled = false
lock_before_suspend = false
allow_empty_password = true
grace_period_seconds = 30
wallpaper = "/home/me/broken.jpg"
layout = "custom"
clock_style = "analog"
widgets = ["weather"]
owner_message = "Call me"
greeting = true

[lockscreen_widgets]
enabled = true

[plugins]
enabled = ["me/plugin"]
)";

  void checkPlain(const Config& config, Look look) {
    const LockscreenConfig& lockscreen = lockscreenSettings(config);
    TEST_CHECK(!lockscreen.enabled);
    TEST_CHECK(!lockscreen.lockBeforeSuspend);
    TEST_CHECK(lockscreen.allowEmptyPassword);
    TEST_CHECK(!lockscreen.face);
    TEST_CHECK(!lockscreen.fingerprint);
    TEST_CHECK(lockscreen.gracePeriodSeconds == 0);
    TEST_CHECK(lockscreen.wallpaper.empty());
    TEST_CHECK(lockscreen.layout == std::string("centered"));
    TEST_CHECK(lockscreen.clockStyle == std::string("classic"));
    TEST_CHECK(lockscreen.widgets.empty());
    TEST_CHECK(lockscreen.transitions.empty());
    TEST_CHECK(!lockscreen.greeting);
    TEST_CHECK(!config.features.get<LockscreenWidgetsConfig>().enabled);
    TEST_CHECK(!wallpaperSettings(config).enabled);
    TEST_CHECK(config.features.get<PluginsConfig>().enabled.empty());
    TEST_CHECK(offlineMode(config));
    const bool kept = look == Look::Plain;
    TEST_CHECK(localeSettings(config).lang == std::string(kept ? "ne" : ""));
    TEST_CHECK(accessibilitySettings(config).highContrast == kept);
    TEST_CHECK((accessibilitySettings(config).textScale > 1.3F) == kept);
    TEST_CHECK((accessibilitySettings(config).uiScale > 1.2F) == kept);
    TEST_CHECK(onScreenKeyboardSettings(config).enabled != kept);
  }

  // The plain settings through the real reader, with the user's own files left as they were.
  void test_own_settings(const fs::path& root, Look look) {
    const fs::path user = root / "home/.config/andromeda/shell/config.toml";
    write(user, kUser);
    ::setenv("XDG_CONFIG_HOME", (root / "home/.config").c_str(), 1);
    ::setenv("XDG_STATE_HOME", (root / "home/.local/state").c_str(), 1);
    TEST_CHECK(localeSettings(ConfigService().config()).lang == std::string("ne"));
    lock_recovery::enterOwnSettings(look);
    TEST_CHECK(std::string(std::getenv("XDG_CONFIG_HOME")).starts_with((root / "run").string()));
    TEST_CHECK(read(user) == std::string(kUser));
    checkPlain(ConfigService().config(), look);
    // The PAM helper gets the user's directories back, and one that was not set stays unset.
    lock_recovery::restoreUserEnvironment();
    TEST_CHECK(std::getenv("XDG_CONFIG_HOME") == (root / "home/.config").string());
    TEST_CHECK(std::getenv("XDG_DATA_HOME") == nullptr);
    TEST_CHECK(localeSettings(ConfigService().config()).lang == "ne");
  }

  // A file that takes the reader too long (a fifo nobody writes) costs its time limit and no more.
  void test_settings_that_hang(const fs::path& root) {
    const fs::path dir = root / "home/.config/andromeda/shell";
    fs::remove_all(dir);
    fs::create_directories(dir);
    TEST_CHECK(::mkfifo((dir / "config.toml").c_str(), 0600) == 0);
    ::setenv("XDG_CONFIG_HOME", (root / "home/.config").c_str(), 1);
    lock_recovery::enterOwnSettings(Look::Plain);
    const ConfigService config;
    const LockscreenConfig& lockscreen = lockscreenSettings(config.config());
    TEST_CHECK(lockscreen.enabled);
    TEST_CHECK(!lockscreen.allowEmptyPassword);
    TEST_CHECK(!lockscreen.face);
    TEST_CHECK(lockscreen.gracePeriodSeconds == 0);
  }

} // namespace

TEST_MAIN(lock_recovery) {
  std::string name = (fs::temp_directory_path() / "lock-recovery-XXXXXX").string();
  const fs::path root = ::mkdtemp(name.data());
  fs::create_directories(root / "run");
  ::setenv("XDG_RUNTIME_DIR", (root / "run").c_str(), 1);
  ::setenv("HOME", (root / "home").c_str(), 1);
  ::setenv("XDG_CONFIG_DIRS", (root / "none").c_str(), 1);
  test_crash_count();
  test_own_settings(root, Look::Plain);
  test_own_settings(root, Look::Bare);
  test_settings_that_hang(root);
  std::error_code ec;
  fs::remove_all(root, ec);
  return 0;
}
