#pragma once

#include "config/color_spec.h"
#include "config/enum_option.h"
#include "render/core/wallpaper_types.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct Config;

struct WallpaperMonitorOverride {
  std::string match;
  std::optional<bool> enabled;
  std::optional<ColorSpec> fillColor;
  std::optional<std::string> directory;
  std::optional<std::string> directoryLight;
  std::optional<std::string> directoryDark;

  bool operator==(const WallpaperMonitorOverride&) const = default;
};

struct WallpaperAutomationConfig {
  enum class Order : std::uint8_t {
    Random = 0,
    Alphabetical = 1,
    TimeOfDay = 2, // the four pictures below, by the sun (docs: wallpaper, "Time of day")
  };

  bool enabled = false;
  std::int32_t intervalSeconds = 1800;
  Order order = Order::Random;
  // A picture for each part of the day; an empty one shows the nearest that is set.
  std::string morning;
  std::string day;
  std::string evening;
  std::string night;

  bool operator==(const WallpaperAutomationConfig&) const = default;
};

// How a wallpaper that moves plays ([wallpaper.live]), on the desktop and on the lock screen.
struct WallpaperLiveConfig {
  enum class Play : std::uint8_t { Always = 0, PluggedIn = 1, Never = 2 };
  enum class Motion : std::uint8_t { Normal = 0, Calm = 1 };
  enum class Smoothness : std::uint8_t { Low = 0, Medium = 1, High = 2 };

  Play play = Play::Always;
  bool pauseInPowerSaver = true;
  Motion motion = Motion::Normal;
  Smoothness smoothness = Smoothness::Medium;

  bool operator==(const WallpaperLiveConfig&) const = default;
};

struct WallpaperConfig {
  bool enabled = true;
  WallpaperFillMode fillMode = WallpaperFillMode::Crop;
  std::optional<ColorSpec> fillColor;
  std::vector<WallpaperTransition> transitions = {WallpaperTransition::Fade,    WallpaperTransition::Wipe,
                                                  WallpaperTransition::Disc,    WallpaperTransition::Stripes,
                                                  WallpaperTransition::Zoom,    WallpaperTransition::Honeycomb,
                                                  WallpaperTransition::Vortex,  WallpaperTransition::Pixel,
                                                  WallpaperTransition::Diamond, WallpaperTransition::Golden,
                                                  WallpaperTransition::Melt};
  bool transitionOnStartup = false;
  std::string directory;      // empty = XDG_PICTURES_DIR
  std::string directoryLight; // empty = directory
  std::string directoryDark;  // empty = directory
  bool perMonitorDirectories = false;
  WallpaperAutomationConfig automation;
  WallpaperLiveConfig live;
  std::vector<WallpaperMonitorOverride> monitorOverrides;

  bool operator==(const WallpaperConfig&) const = default;
};

constexpr EnumOption<WallpaperFillMode> kWallpaperFillModes[] = {
    {WallpaperFillMode::Center, "center", "settings.options.wallpaper.fill.center"},
    {WallpaperFillMode::Crop, "crop", "settings.options.wallpaper.fill.crop"},
    {WallpaperFillMode::Fit, "fit", "settings.options.wallpaper.fill.fit"},
    {WallpaperFillMode::Stretch, "stretch", "settings.options.wallpaper.fill.stretch"},
    {WallpaperFillMode::Repeat, "repeat", "settings.options.wallpaper.fill.repeat"},
    {WallpaperFillMode::Span, "span", "settings.options.wallpaper.fill.span"},
};

constexpr EnumOption<WallpaperAutomationConfig::Order> kWallpaperAutomationOrders[] = {
    {WallpaperAutomationConfig::Order::Random, "random", "settings.options.wallpaper.order.random"},
    {WallpaperAutomationConfig::Order::Alphabetical, "alphabetical", "settings.options.wallpaper.order.alphabetical"},
    {WallpaperAutomationConfig::Order::TimeOfDay, "time-of-day", "settings.options.wallpaper.order.time-of-day"},
};

constexpr EnumOption<WallpaperLiveConfig::Play> kWallpaperLivePlays[] = {
    {WallpaperLiveConfig::Play::Always, "always", "settings.options.wallpaper.live-play.always"},
    {WallpaperLiveConfig::Play::PluggedIn, "plugged-in", "settings.options.wallpaper.live-play.plugged-in"},
    {WallpaperLiveConfig::Play::Never, "never", "settings.options.wallpaper.live-play.never"},
};

constexpr EnumOption<WallpaperLiveConfig::Motion> kWallpaperLiveMotions[] = {
    {WallpaperLiveConfig::Motion::Normal, "normal", "settings.options.wallpaper.live-motion.normal"},
    {WallpaperLiveConfig::Motion::Calm, "calm", "settings.options.wallpaper.live-motion.calm"},
};

constexpr EnumOption<WallpaperLiveConfig::Smoothness> kWallpaperLiveSmoothness[] = {
    {WallpaperLiveConfig::Smoothness::Low, "low", "settings.options.wallpaper.live-smoothness.low"},
    {WallpaperLiveConfig::Smoothness::Medium, "medium", "settings.options.wallpaper.live-smoothness.medium"},
    {WallpaperLiveConfig::Smoothness::High, "high", "settings.options.wallpaper.live-smoothness.high"},
};

constexpr EnumOption<WallpaperTransition> kWallpaperTransitions[] = {
    {WallpaperTransition::Diamond, "diamond", "settings.options.wallpaper.transition.diamond"},
    {WallpaperTransition::Disc, "disc", "settings.options.wallpaper.transition.disc"},
    {WallpaperTransition::Fade, "fade", "settings.options.wallpaper.transition.fade"},
    {WallpaperTransition::Golden, "golden", "settings.options.wallpaper.transition.golden"},
    {WallpaperTransition::Honeycomb, "honeycomb", "settings.options.wallpaper.transition.honeycomb"},
    {WallpaperTransition::Melt, "melt", "settings.options.wallpaper.transition.melt"},
    {WallpaperTransition::Pixel, "pixel", "settings.options.wallpaper.transition.pixel"},
    {WallpaperTransition::Stripes, "stripes", "settings.options.wallpaper.transition.stripes"},
    {WallpaperTransition::Vortex, "vortex", "settings.options.wallpaper.transition.vortex"},
    {WallpaperTransition::Wipe, "wipe", "settings.options.wallpaper.transition.wipe"},
    {WallpaperTransition::Zoom, "zoom", "settings.options.wallpaper.transition.zoom"},
};

// The [wallpaper] settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const WallpaperConfig& wallpaperSettings(const Config& config);
