#pragma once

#include <cstdint>

struct Config;

enum class WindowSwitcherStyle : std::uint8_t {
  Carousel = 0,
  Compact = 1,
};

// [shell.window_switcher]
struct WindowSwitcherSettings {
  WindowSwitcherStyle style = WindowSwitcherStyle::Carousel;
  bool mru = false;
  bool showAllOutputs = true;
  bool currentWorkspaceOnly = false;

  bool operator==(const WindowSwitcherSettings&) const = default;
};

// The window switcher's settings in a loaded config. A reload or a write of any setting ends the reference: do not
// store it.
[[nodiscard]] const WindowSwitcherSettings& windowSwitcherSettings(const Config& config);
