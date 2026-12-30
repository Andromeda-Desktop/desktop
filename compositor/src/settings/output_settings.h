#pragma once

#include "core/auto_rotate.h"
#include "layout/layout_mode.h"
#include "settings/value_parse.h"
#include "settings/workspace_axis.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace andromeda {

  // What a closed lid does to a built-in panel while another display is on the desktop.
  enum class LidClose : uint8_t { Disable, Keep };

  enum class VrrMode {
    Disabled,
    Always,
    Fullscreen,
    // Like Fullscreen, but counts fullscreen windows on every workspace of the output, not only the active one.
    FullscreenAny,
    // Like Fullscreen, but only for a game, and never at the price of a mode change, which blanks some displays.
    Games,
  };

  enum class HdrMode {
    Off,
    On,
    Auto,
    Fullscreen,
  };
  enum class SdrTransfer {
    Gamma22,
    Srgb,
  };
  [[nodiscard]] constexpr std::string_view hdrModeName(HdrMode mode) {
    switch (mode) {
    case HdrMode::Off:
      return "off";
    case HdrMode::On:
      return "on";
    case HdrMode::Auto:
      return "auto";
    case HdrMode::Fullscreen:
      return "fullscreen";
    }
    return "off";
  }
  [[nodiscard]] constexpr bool vrrEnabled(VrrMode mode, bool fullscreen) {
    return mode == VrrMode::Always || (mode != VrrMode::Disabled && fullscreen);
  }
  [[nodiscard]] constexpr bool hdrEnabled(HdrMode mode, bool fullscreen, bool autoEligible) {
    return mode == HdrMode::On
        || (mode == HdrMode::Auto && autoEligible)
        || (mode == HdrMode::Fullscreen && fullscreen);
  }
  [[nodiscard]] constexpr bool effectiveVrrEnabled(
      VrrMode outputMode, bool outputFullscreen, std::optional<VrrMode> windowMode, bool windowFullscreen
  ) {
    return windowMode ? vrrEnabled(*windowMode, windowFullscreen) : vrrEnabled(outputMode, outputFullscreen);
  }
  // A window's rule has the last word; without one the display allows it and the client asks.
  [[nodiscard]] constexpr bool
  tearingEnabled(bool outputAllowed, std::optional<bool> windowOverride, bool clientHintAsync) {
    return windowOverride.value_or(outputAllowed && clientHintAsync);
  }
  struct OutputRule {
    std::string name;
    // False powers the monitor off, removes it from the layout, and hides its
    // workspaces from the desktop. Content is preserved while disabled.
    bool enabled = true;
    std::optional<OutputMode> mode;
    std::optional<std::array<int, 2>> position;
    std::optional<double> scale;
    std::optional<int> transform;
    VrrMode vrr = VrrMode::Games;
    bool focusAtStartup = false;
    // Global safety gate. Even a client async hint or a window-rule override
    // cannot request tearing unless the owning output enables it.
    bool allowTearing = false;
    // Allow eligible fullscreen buffers to bypass composition on this output.
    bool directScanout = true;
    // Whether a window that keeps changing may have a display plane of its own. Unset: what suits the display
    // (output/direct_scanout.h overlayPlanesFor).
    std::optional<bool> overlayPlanes;
    HdrMode hdr = HdrMode::Off;
    float sdrWhite = 203.0F;
    SdrTransfer sdrTransfer = SdrTransfer::Gamma22;
    std::optional<std::string> screenEffect; // "off" disables the default
    // Corrects SDR colors for the display: the absolute path of its ICC profile, "display" for what the display says of
    // itself, or empty for none.
    std::string colorProfile;
    // Render bit depth for SDR output: 8 (default) or 10 for 10-bit SDR.
    int bitDepth = 8;
    // Explicit workspace inventory. A count creates anonymous positional
    // members, while a string list creates named members. Omitted is dynamic.
    using WorkspaceInventory = std::variant<size_t, std::vector<std::string>>;
    std::optional<WorkspaceInventory> workspaces;
    // Smallest workspace count a dynamic output keeps. Rejected alongside an
    // explicit inventory, which already states an exact count.
    int minWorkspaces = 1;
    // Wrap a workspace step around the ends of the inventory instead of stopping
    // there: workspace-next/previous and the window and column move variants that
    // name a step.
    bool cyclicWorkspaces = false;
    // Descriptor or connector of the output this one mirrors instead of joining the desktop.
    std::optional<std::string> mirror;
    // Direction this output's workspaces are arranged along. Scrolling layouts on
    // it scroll perpendicular to this.
    WorkspaceAxis workspaceAxis = WorkspaceAxis::Vertical;
    // Built-in panels only. Disable takes the panel off the desktop while the lid is closed; nothing is saved.
    LidClose lidClose = LidClose::Keep;
    // Built-in panels only. When the panel turns with the computer; the turn is never saved.
    AutoRotate autoRotate = AutoRotate::Tablet;
    // The wl_output_transform a turning panel is held at, or unset while it is free to turn.
    std::optional<int> rotationLock;
    struct Layout {
      // Layout mode inherited by workspaces on this output.
      std::optional<LayoutMode> mode;
      struct Scrolling {
        // Initial strip-axis extent inherited by workspaces on this output.
        std::optional<double> defaultExtentFraction;
        bool operator==(const Scrolling&) const = default;
      } scrolling;
      bool operator==(const Layout&) const = default;
    } layout;
    bool operator==(const OutputRule&) const = default;
  };

  // Black rounded corners drawn over every output, above all surfaces.
  struct ScreenCornersSettings {
    bool enabled = false;
    // Logical pixels; the size of the square each corner occupies.
    int size = 32;
    bool operator==(const ScreenCornersSettings&) const = default;
  };

  struct DrmSettings {
    // Absolute card or render-node paths. Either node excludes the whole GPU.
    std::vector<std::string> ignoredDevices;
    // Canonical PCI domain:bus:slot.function addresses.
    std::vector<std::string> ignoredPciAddresses;

    [[nodiscard]] bool configured() const { return !ignoredDevices.empty() || !ignoredPciAddresses.empty(); }
    bool operator==(const DrmSettings&) const = default;
  };

  // The screen corner settings of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const ScreenCornersSettings& screenCornersSettings();

} // namespace andromeda
