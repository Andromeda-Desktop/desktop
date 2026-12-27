#pragma once

#include <string_view>

namespace andromeda {
  struct Config;

  // A compositor that keeps crashing takes every window along, and after the third crash in a minute systemd ends the
  // session (andromeda.service). The next login would read the same settings. So the start after two crashes in a
  // minute is plain: no effects, no window rules, no start commands of the user's. Screens, input and shortcuts stay.
  // Nothing is written to a settings file. The config-reload action brings the user's settings back.
  inline constexpr double kPlainStartWindowS = 60.0;
  inline constexpr int kPlainStartCrashes = 2;

  // `crashes`: what the unit's ExecStopPost counted (protocol/crash_times.h); `now`: seconds after boot.
  [[nodiscard]] bool plainStartDue(std::string_view crashes, double now);

  // Leaves out of `config` what a plain start does without. Before applyLiveAppearance().
  void applyPlainStart(Config& config);

} // namespace andromeda
