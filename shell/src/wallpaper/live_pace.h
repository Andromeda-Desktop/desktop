#pragma once

#include "wallpaper/wallpaper_settings.h"

// What the machine is doing that a live wallpaper gives way to.
struct LiveConditions {
  bool powerSaver = false;
  bool onBattery = false;
  bool reduceMotion = false;

  bool operator==(const LiveConditions&) const = default;
};

struct LivePace {
  bool plays = false;
  double shortest = 1.0; // s from one frame to the next, at least
  double speed = 1.0;

  bool operator==(const LivePace&) const = default;
};

// Reduce Motion holds a live wallpaper still whatever the settings say.
[[nodiscard]] constexpr LivePace livePace(const WallpaperLiveConfig& config, const LiveConditions& now) noexcept {
  const bool allowed = config.play == WallpaperLiveConfig::Play::Always
      || (config.play == WallpaperLiveConfig::Play::PluggedIn && !now.onBattery);
  LivePace pace;
  pace.plays = allowed && !now.reduceMotion && !(config.pauseInPowerSaver && now.powerSaver);
  switch (config.smoothness) {
  case WallpaperLiveConfig::Smoothness::Low: pace.shortest = 1.0 / 15.0; break;
  case WallpaperLiveConfig::Smoothness::Medium: pace.shortest = 1.0 / 30.0; break;
  case WallpaperLiveConfig::Smoothness::High: pace.shortest = 1.0 / 60.0; break;
  }
  constexpr double kOnBattery = 1.0 / 15.0;
  if (now.onBattery && pace.shortest < kOnBattery) {
    pace.shortest = kOnBattery;
  }
  pace.speed = config.motion == WallpaperLiveConfig::Motion::Calm ? 0.5 : 1.0;
  return pace;
}
