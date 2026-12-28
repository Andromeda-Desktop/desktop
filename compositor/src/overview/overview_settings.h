#pragma once

#include <cstdint>

namespace andromeda {

  // `[overview] style`; same order as ov::Style.
  enum class OverviewStyle : uint8_t {
    Spaces,
    TaskView,
    Strip,
    Deck,
    Grid,
  };

  // `[overview] titles`: when a window card shows its title capsule.
  enum class OverviewTitles : uint8_t {
    Hover,
    Always,
  };

  struct OverviewSettings {
    // How the overview arranges workspaces (overview/style.h): Spaces (thumbs on top, current workspace below),
    // TaskView (current workspace spread out, desktops along the bottom), Strip (a zoomed row per
    // workspace), Deck (workspaces fanned along a horizontal perspective carousel) or Grid (every workspace in rows
    // and columns, the hovered one enlarged).
    OverviewStyle style = OverviewStyle::Spaces;
    // Title capsule under each window card: always, or only on the hovered or selected card.
    OverviewTitles titles = OverviewTitles::Always;
    // Strip only: each workspace row's scale.
    double zoom = 0.62;
    // Touchpad travel and wheel accumulation in the overview, by the physical direction of the movement rather
    // than the output's workspace axis. Independent of an input device's own scroll_factor.
    double scrollFactorHorizontal = 1.0;
    double scrollFactorVertical = 1.0;
    // Blur the wallpaper behind the filmstrip while the overview is visible. Uses [appearance.blur] parameters;
    // inert when appearance blur is disabled.
    bool backgroundBlur = true;
    // Mirror the output's background- and bottom-layer surfaces inside every workspace preview instead of the flat
    // colors.overview.workspace_background fill. The real bottom layer is hidden while the overview is open, so a
    // surface there appears once per workspace rather than twice at two scales.
    bool workspaceWallpaper = true;
    bool operator==(const OverviewSettings&) const = default;
  };

  // The overview settings of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const OverviewSettings& overviewSettings();

} // namespace andromeda
