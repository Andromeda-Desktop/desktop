#include "shell/lockscreen/lock_recovery.h"

#include "config/config_service.h"
#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "protocols/crash_times.h"
#include "protocols/guarded_read.h"
#include "protocols/xdg_dirs.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>
#include <unistd.h>

namespace lock_recovery {

  namespace {

    constexpr Logger kLog("lock-recovery");

    // The user's files are read within this time or not at all.
    constexpr std::chrono::seconds kReadLimit{2};

    // Copies user[section][key] when it is there.
    void keep(const toml::table& user, toml::table& out, std::string_view section, std::string_view key) {
      const toml::table* from = user[section].as_table();
      const toml::node* value = from != nullptr ? from->get(key) : nullptr;
      if (value == nullptr) {
        return;
      }
      auto [at, added] = out.emplace<toml::table>(section);
      at->second.as_table()->insert_or_assign(key, *value);
    }

    void set(toml::table& out, std::string_view section, std::string_view key, auto value) {
      auto [at, added] = out.emplace<toml::table>(section);
      at->second.as_table()->insert_or_assign(key, std::move(value));
    }

    std::optional<std::string> readUserSettings(Look look) {
      return andromeda::guardedRead(kReadLimit, [look] {
        const ConfigService config;
        return settingsText(*config.configTable(), look);
      });
    }

    // What decides where files are read from. The ones without XDG win over the XDG directories, or name files of a
    // developer or a setup on trial.
    constexpr std::array kUserVariables{
        "XDG_CONFIG_HOME",      "XDG_STATE_HOME",        "XDG_DATA_HOME",        "XDG_CACHE_HOME",
        "XDG_CONFIG_DIRS",      "ANDROMEDA_CONFIG_HOME", "NOCTALIA_CONFIG_HOME", "ANDROMEDA_STATE_HOME",
        "NOCTALIA_STATE_HOME",  "ANDROMEDA_DATA_HOME",   "NOCTALIA_DATA_HOME",   "ANDROMEDA_SETUP_DIR",
        "ANDROMEDA_DEV_TOKENS",
    };
    constexpr const char* kPlainMark = "ANDROMEDA_LOCK_PLAIN";

    std::string savedName(const char* name) { return std::string("ANDROMEDA_LOCK_USER_") + name; }

    void setDirectory(const char* name, const std::filesystem::path& dir) {
      std::error_code ec;
      std::filesystem::create_directories(dir, ec);
      ::setenv(name, dir.c_str(), 1);
    }

  } // namespace

  int recentCrashes(std::string_view text, double now) {
    return andromeda::crash_times::count(text, now - kWindowSeconds, now);
  }

  Look lookAfter(int crashes) {
    return crashes >= kCrashesToBare ? Look::Bare : crashes >= kCrashesToPlain ? Look::Plain : Look::Full;
  }

  std::filesystem::path crashFile() {
    const std::string runtime = xdg::runtimeDir();
    return runtime.empty() ? std::filesystem::path{} : std::filesystem::path(runtime) / "andromeda-lock-crashes";
  }

  Look currentLook() {
    return lookAfter(recentCrashes(andromeda::crash_times::read(crashFile()), andromeda::crash_times::now()));
  }

  bool crashedLately() {
    return recentCrashes(andromeda::crash_times::read(crashFile()), andromeda::crash_times::now()) > 0;
  }

  void forgetCrashes() {
    std::error_code ec;
    std::filesystem::remove(crashFile(), ec);
  }

  std::string settingsText(const toml::table& user, Look look) {
    toml::table out;
    // A lock screen the user switched off stays off, and an account without a password stays one: PAM still decides.
    for (const char* key : {"enabled", "lock_before_suspend", "lock_after_screen_off", "allow_empty_password"}) {
      keep(user, out, "lockscreen", key);
    }
    if (look != Look::Bare) {
      for (const char* key : {"lang", "time_format", "date_format"}) {
        keep(user, out, "shell", key);
      }
      for (const char* key : {"ui_scale", "text_scale", "high_contrast"}) {
        keep(user, out, "accessibility", key);
      }
      for (const char* key : {"enabled", "open"}) {
        keep(user, out, "on_screen_keyboard", key);
      }
    }
    for (const char* key : {"face", "fingerprint", "logo", "eye", "greeting", "clock_motion"}) {
      set(out, "lockscreen", key, false);
    }
    set(out, "lockscreen", "layout", std::string("centered"));
    set(out, "lockscreen", "clock_style", std::string("classic"));
    set(out, "lockscreen", "clock_material", std::string("solid"));
    set(out, "lockscreen", "bottom_slot", std::string("none"));
    set(out, "lockscreen", "transition", toml::array{});
    set(out, "lockscreen_widgets", "enabled", false);
    set(out, "wallpaper", "enabled", false);
    set(out, "wallpaper", "fill_color", std::string("#1e1e22"));
    set(out, "weather", "enabled", false);
    set(out, "shell", "offline_mode", true);
    set(out, "plugins", "auto_update", std::string("none"));
    std::ostringstream text;
    text << out << '\n';
    return text.str();
  }

  void enterOwnSettings(Look look) {
    const std::string runtime = xdg::runtimeDir();
    if (look == Look::Full || runtime.empty()) {
      return;
    }
    std::optional<std::string> settings = readUserSettings(look);
    if (!settings.has_value()) {
      kLog.warn("the user's settings stopped the reader; the lock screen uses its own");
      settings = settingsText({}, look);
    }
    const std::filesystem::path home = std::filesystem::path(runtime) / "andromeda" / "lock-plain";
    std::error_code ec;
    std::filesystem::remove_all(home, ec);
    for (const char* name : kUserVariables) {
      if (const char* value = std::getenv(name); value != nullptr) {
        ::setenv(savedName(name).c_str(), value, 1);
      }
      ::unsetenv(name);
    }
    ::setenv(kPlainMark, "1", 1);
    setDirectory("XDG_CONFIG_HOME", home / "config");
    setDirectory("XDG_STATE_HOME", home / "state");
    setDirectory("XDG_DATA_HOME", home / "data");
    setDirectory("XDG_CACHE_HOME", home / "cache");
    setDirectory("XDG_CONFIG_DIRS", home / "system");
    if (!andromeda::writeFileReplacing(home / "config/andromeda/shell/config.toml", *settings, 0600, 0700)) {
      kLog.warn("cannot write the settings of the plain lock screen; it uses the built-in ones");
    }

    if (look == Look::Bare) {
      // Mesa's software renderer, also on a machine where another vendor's driver is the first choice.
      ::setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
      constexpr const char* kMesa = "/usr/share/glvnd/egl_vendor.d/50_mesa.json";
      if (::access(kMesa, R_OK) == 0) {
        ::setenv("__EGL_VENDOR_LIBRARY_FILENAMES", kMesa, 1);
      }
    }
  }

  void restoreUserEnvironment() {
    if (std::getenv(kPlainMark) == nullptr) {
      return;
    }
    for (const char* name : kUserVariables) {
      const std::string saved = savedName(name);
      if (const char* value = std::getenv(saved.c_str()); value != nullptr) {
        ::setenv(name, value, 1);
      } else {
        ::unsetenv(name);
      }
      ::unsetenv(saved.c_str());
    }
    ::unsetenv(kPlainMark);
  }

} // namespace lock_recovery
