#pragma once

#include "config/enum_option.h"

#include <cstdint>

struct Config;

enum class DesktopIconsCorner : std::uint8_t { TopLeft, TopRight };

constexpr EnumOption<DesktopIconsCorner> kDesktopIconsCorners[] = {
    {DesktopIconsCorner::TopLeft, "top_left", "settings.options.corner.top-left"},
    {DesktopIconsCorner::TopRight, "top_right", "settings.options.corner.top-right"},
};

// [desktop_icons]
// Desktop icons (DL3, .agent/DESIGN.md "Desktop icons"): ~/Desktop on the wallpaper. The macOS and Windows desktop
// layouts turn them on; the column starts at their corner.
struct DesktopIconsConfig {
  bool enabled = true;
  DesktopIconsCorner startCorner = DesktopIconsCorner::TopLeft;
  std::int32_t iconSize = 64;
  bool stacks = false; // Use Stacks: files grouped by kind (FILES-UI-SPEC §20)
  bool snapToGrid = true; // off: an icon stays where it is dropped

  bool operator==(const DesktopIconsConfig&) const = default;
};

// The desktop icon settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const DesktopIconsConfig& desktopIconsSettings(const Config& config);
