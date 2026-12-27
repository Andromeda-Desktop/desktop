#pragma once

#include "protocols/toml.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Safe mode: after repeated crashes the shell starts without the user's plugins and extras, says so on a card
// (shell/safe_mode/safe_mode_panel.h) and goes back with one press. session/andromeda-shell.service writes one line per
// crash to crashFile() and removes both files when the shell ends on purpose, so the next login is a normal one. No
// settings file is written by itself while it lasts.
namespace safe_mode {

  enum class Level : std::uint8_t {
    Off,
    Safe, // no plugins, desktop widgets, own commands, own bar or wallpaper, saved histories
    Bare, // only what reading, typing and locking need
  };

  // Three crashes within five minutes; two more within ten minutes of safe mode leave out the rest.
  inline constexpr double kWindowSeconds = 300.0;
  inline constexpr int kCrashesToSafe = 3;
  inline constexpr double kBareWindowSeconds = 600.0;
  inline constexpr int kCrashesToBare = 2;

  // What stateFile() holds: the level and the time after boot it started at.
  struct State {
    Level level = Level::Off;
    double since = 0.0;
    bool operator==(const State&) const = default;
  };
  [[nodiscard]] State parseState(std::string_view text, double now);
  [[nodiscard]] std::string stateText(const State& state);
  // `crashes` is what crashFile() holds, `before` the state of the shell that ended.
  [[nodiscard]] State decide(std::string_view crashes, const State& before, double now);

  [[nodiscard]] std::filesystem::path crashFile();
  [[nodiscard]] std::filesystem::path stateFile();

  // The settings in effect at `level`, and the part of `table` that is not.
  [[nodiscard]] toml::table settings(const toml::table& user, Level level);
  [[nodiscard]] toml::table hidden(const toml::table& table, Level level);
  // The desktop layout the user's files describe, without the compositor's half.
  [[nodiscard]] std::string_view layoutOf(const toml::table& user);

  // Decides the level and sets it up: call it before the first ConfigService.
  void begin();
  [[nodiscard]] Level level();
  [[nodiscard]] inline bool active() { return level() != Level::Off; }

  // What the user calls the plugin `id` ("author/plugin"): the name in its files, or one made of the id.
  [[nodiscard]] std::string pluginName(std::string_view id);

  // The next start is a normal one.
  void forget();

} // namespace safe_mode
