#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace andromeda {

  // When a built-in panel turns with the computer (auto_rotate).
  enum class AutoRotate : uint8_t { Tablet, Always, Never };

  // The edge of the panel that points up, in the values of System1 Sensors.Orientation. Unknown: no reading yet.
  enum class PanelEdgeUp : uint8_t { Unknown, Top, Left, Bottom, Right };

  // Folded back or without its keyboard: the tablet switch says so, and without one a touchscreen with no mouse or
  // touchpad next to it.
  [[nodiscard]] constexpr bool usedAsTablet(std::optional<bool> tabletSwitch, bool touchscreen, bool pointer) {
    return tabletSwitch.value_or(touchscreen && !pointer);
  }

  // The wl_output_transform that keeps the picture upright, or nullopt for Unknown.
  [[nodiscard]] std::optional<int> uprightTransform(PanelEdgeUp edge);

  struct AutoRotateState {
    AutoRotate mode = AutoRotate::Tablet;
    bool tablet = false;
    PanelEdgeUp edge = PanelEdgeUp::Unknown;
    // rotation_lock: the wl_output_transform the user holds the panel at.
    std::optional<int> locked = std::nullopt;
    // The user picked a transform by hand while the panel stood on this edge: that choice holds until it turns.
    std::optional<PanelEdgeUp> dismissed = std::nullopt;
  };

  // The panel turns with the computer now, so its sensor is needed.
  [[nodiscard]] constexpr bool autoRotates(const AutoRotateState& state) {
    return !state.locked && (state.mode == AutoRotate::Always || (state.mode == AutoRotate::Tablet && state.tablet));
  }

  // What the panel shows: Chosen is the transform its user set, Kept is whatever it shows now.
  struct PanelTurn {
    enum class Kind : uint8_t { Chosen, Kept, Turned };
    Kind kind = Kind::Chosen;
    int transform = 0;

    bool operator==(const PanelTurn&) const = default;
  };
  [[nodiscard]] PanelTurn panelTurn(const AutoRotateState& state);

  struct PanelSize {
    int width = 0;
    int height = 0;
  };

  // How far a display at `position` moves when the panel at `panel` goes from `before` to `after`: what sat right of or
  // below the panel stays next to it. Every value is what the user arranged, without a turn.
  [[nodiscard]] std::array<int, 2>
  shiftBesideTurn(std::array<int, 2> panel, PanelSize before, PanelSize after, std::array<int, 2> position);

} // namespace andromeda
