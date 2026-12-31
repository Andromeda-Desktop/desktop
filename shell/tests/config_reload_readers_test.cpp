// A reload callback runs only when something its `reads` names changed, and every one runs after a reload that
// cannot say what changed.

#include "config/config_service.h"
#include "config/locale_settings.h"
#include "config/config_types.h"
#include "config/theme_settings.h"
#include "idle/idle_settings.h"
#include "notification/notification_settings.h"
#include "protocols/async_file_writer.h"
#include "tests/async_file_wait.h"
#include "tests/test_main.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <tuple>
#include <unistd.h>

namespace {

  int g_failures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "config_reload_readers: FAIL: {}", message);
      ++g_failures;
    }
  }

  void writeFile(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    out << content;
  }

} // namespace

TEST_MAIN(config_reload_readers) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("andromeda-reload-readers-" + std::to_string(::getpid()));
  removeTree(root);
  const std::filesystem::path configFile = root / "config" / "andromeda" / "shell" / "config.toml";
  writeFile(configFile, "");

  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("XDG_CONFIG_DIRS", (root / "system").c_str(), 1);

  {
    ConfigService config;
    std::string calls;
    config.addReloadCallback(
        [](const ConfigChangeSet& change) {
          return change.changed([](const Config& c) { return std::tie(localeSettings(c).lang); });
        },
        [&calls] { calls += 'l'; }, "language"
    );
    config.addReloadCallback(
        [](const ConfigChangeSet& change) {
          return change.changed([](const Config& c) { return std::tie(localeSettings(c).timeFormat); });
        },
        [&calls] { calls += 't'; }, "time-format"
    );
    config.addReloadCallback(
        [](const ConfigChangeSet& change) { return change.changed<ThemeConfig>(); }, [&calls] { calls += 'T'; }, "theme"
    );
    config.addReloadCallback(
        [](const ConfigChangeSet& change) { return change.changed<IdleSettings>(); }, [&calls] { calls += 'i'; }, "idle"
    );
    config.addReloadCallback(
        [](const ConfigChangeSet& change) { return change.changed<NotificationSettings>(); },
        [&calls] { calls += 'n'; }, "notification"
    );

    expect(config.setOverride({"shell", "lang"}, std::string("de")), "the language is written");
    expect(calls == "l", "one value of a section calls its reader and no other");

    calls.clear();
    expect(config.setOverride({"theme", "mode"}, std::string("dark")), "the theme mode is written");
    expect(calls == "T", "a section calls the readers of the whole section");

    calls.clear();
    expect(config.setOverride({"idle", "keep_awake_on_lid"}, true), "an idle setting is written");
    expect(calls == "i", "a feature's settings call that feature's reader");

    calls.clear();
    config.forceReload();
    expect(calls.empty(), "a reload that changes nothing calls no reader of a value");

    writeFile(configFile, "[shell\n");
    config.forceReload();
    expect(calls.empty(), "a file that cannot be read leaves the running config, so it calls no reader of a value");

    writeFile(configFile, "[shell]\ntime_format = \"{:%I:%M}\"\n");
    config.forceReload();
    expect(calls == "t", "the reload that recovers from it calls the readers of what changed");

    calls.clear();
    expect(config.setOverride({"shell", "lang"}, std::string("fr")), "the language is written after the recovery");
    expect(calls == "l", "the reload after the recovery compares again");
  }

  // Two reloads in one walk: each compares with the one before it.
  writeFile(configFile, "");
  ::setenv("XDG_STATE_HOME", (root / "nested-state").c_str(), 1);
  {
    ConfigService config;
    std::string calls;
    const auto readsLang = [](const ConfigChangeSet& change) {
      return change.changed([](const Config& c) { return std::tie(localeSettings(c).lang); });
    };
    config.addReloadCallback(
        readsLang,
        [&] {
          calls += 'a';
          if (localeSettings(config.config()).lang == "de") {
            expect(config.setOverride({"shell", "offline_mode"}, true), "a reload inside a callback");
          }
        },
        "writing"
    );
    config.addReloadCallback(readsLang, [&calls] { calls += 'b'; }, "after");
    expect(config.setOverride({"shell", "lang"}, std::string("de")), "the language is written");
    expect(calls == "ab", "a reload inside a callback leaves what the walk asks about");
  }

  // With no file at all, every load counts everything as changed.
  const std::filesystem::path emptyRoot = root / "empty";
  ::setenv("ANDROMEDA_CONFIG_HOME", (emptyRoot / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (emptyRoot / "state").c_str(), 1);
  {
    ConfigService config;
    int calls = 0;
    config.addReloadCallback(
        [](const ConfigChangeSet& change) { return change.changed<ThemeConfig>(); }, [&calls] { ++calls; }, "theme"
    );
    config.forceReload();
    expect(calls == 1, "a load without any file calls every reader");
  }

  removeTree(root);
  return g_failures == 0 ? 0 : 1;
}
