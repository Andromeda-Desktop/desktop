#pragma once

#include "core/signal.h"
#include "render/core/wallpaper_types.h"

#include <string>

// What one output shows, for what is drawn over the wallpaper.
struct ShownWallpaper {
  // The still picture drawn now; empty during a change, for a colour and where another program draws the wallpaper.
  std::string picture;
  WallpaperFillMode fillMode = WallpaperFillMode::Crop;
  WallpaperSpanParams span{};
  // The drawn or incoming picture as the output shows it; empty when unknown.
  LumaGrid luma;
};

class ShownWallpapers {
public:
  // Emits whenever what an output shows changes, at the start and the end of a change, including
  // automation rotation. Lets consumers pre-warm previews while their UI is closed.
  [[nodiscard]] Signal<>& changed() noexcept { return m_changed; }
  [[nodiscard]] virtual ShownWallpaper shownOn(const std::string& connector) const = 0;

protected:
  ~ShownWallpapers() = default;

  Signal<> m_changed;
};
