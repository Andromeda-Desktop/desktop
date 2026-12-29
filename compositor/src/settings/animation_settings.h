#pragma once

#include "core/animation.h"
#include "design_tokens.h"
#include "settings/appearance_settings.h"
#include "settings/effects.h"

#include <cmath>
#include <map>
#include <optional>
#include <string>

namespace andromeda {

  // A rulebook spring (docs/design/rulebook.md 7.2) as a configurable curve.
  [[nodiscard]] inline AnimationCurve tokenCurve(const Tokens::Spring& token) {
    // The tokens are floats; the decimal they stand for, so that a config stating the same spring equals the default.
    const auto decimal = [](float value) { return std::round(static_cast<double>(value) * 1e3) / 1e3; };
    return {
        .easing = Easing::Spring, .spring = {.damping = decimal(token.damping), .stiffness = decimal(token.stiffness)}
    };
  }

  struct AnimationSettings {
    bool enabled = true;
    // Time scale of every animation: 2 runs twice as fast. Applied once by applyAnimationSpeed() on commit.
    double speed = 1.0;
    int durationMs = 250;
    AnimationCurve curve{.easing = Easing::EaseOutCubic};
    std::map<std::string, BezierCurve> beziers;
    std::map<std::string, SpringConfig> springs;
    // While windows_resize.wait_for_redraw holds the tiles that fill a closed tile's space, an instant close keeps
    // the closed tile's last frame there until they have redrawn and landed.
    bool holdsClosedTile() const { return windowsResize.waitsForClient(enabled) && !(enabled && windowsOut.enabled); }

    struct WindowsIn {
      std::string effect;
      bool enabled = true;
      // Springs derive their own length; duration_ms stays at the shared value for a duration-based curve.
      int durationMs = 250;
      // Rulebook P15: a launch grows from its icon, other opens from scale 0.94.
      AnimationCurve curve = tokenCurve(Tokens::springOpen);
      std::string style = "popin";
      double scale = 0.94;
      bool operator==(const WindowsIn&) const = default;
    } windowsIn;

    struct WindowsOut {
      std::string effect;
      bool enabled = true;
      // A spring derives its own length. A duration_ms here or under [animation] without a curve here selects an
      // ease-out-cubic duration curve; dialogs, dim_unfocused and layers do the same.
      int durationMs = 250;
      // The timeline of `fade_out` runs to 1e-4 of the travel, ~190 ms; the last visible level (1/256) is reached
      // near 120 ms.
      AnimationCurve curve = tokenCurve(Tokens::springFadeOut);
      std::string style = "popin";
      double scale = 0.96; // rulebook P16
      bool operator==(const WindowsOut&) const = default;
    } windowsOut;

    struct WindowsMove {
      std::string effect;
      bool enabled = true;
      int durationMs = 250;
      AnimationCurve curve = tokenCurve(Tokens::springMove);
      bool operator==(const WindowsMove&) const = default;
    } windowsMove;

    // The size half of a tiled window's layout change; windows_move keeps the position.
    struct WindowsResize {
      bool enabled = true;
      int durationMs = 250;
      AnimationCurve curve = tokenCurve(Tokens::springMove);
      // While the size does not animate, a reflow that resizes tiles keeps showing their frames, and hides openers,
      // until every resized client has redrawn (or kRedrawWaitMs passes), then lands in one frame.
      bool waitForRedraw = false;
      bool waitsForClient(bool animationEnabled) const { return waitForRedraw && !(animationEnabled && enabled); }
      bool operator==(const WindowsResize&) const = default;
    } windowsResize;

    struct Workspaces {
      std::string style = "slide";
      std::string effect;
      bool enabled = true;
      int durationMs = 250;
      // Carries the release velocity of a gesture.
      AnimationCurve curve = tokenCurve(Tokens::springPage);
      bool operator==(const Workspaces&) const = default;
    } workspaces;

    struct Overview {
      std::string effect;
      bool enabled = true;
      int durationMs = 250;
      // While this is a spring, the close runs on `close` and a gesture release on `page` (rulebook 7.2); a duration
      // curve drives all three.
      AnimationCurve curve = tokenCurve(Tokens::springOpen);
      // Filmstrip movement between workspace previews, for the wheel, the keyboard and touchpad releases alike. A
      // spring curve settles from the current position and carries the release velocity of a gesture; any other
      // curve runs over duration_ms and ignores it. A card reflow runs on `move` while this is a spring, else on it.
      AnimationCurve workspaceCurve = tokenCurve(Tokens::springPage);
      bool operator==(const Overview&) const = default;
    } overview;

    struct Scratchpad {
      std::string effect;
      bool enabled = true;
      int durationMs = 250;
      AnimationCurve curve = tokenCurve(Tokens::springOpen);
      // Hiding; a configured curve drives it too.
      AnimationCurve hideCurve = tokenCurve(Tokens::springClose);
      double dim = 0.8;
      bool blur = false;
      bool operator==(const Scratchpad&) const = default;
    } scratchpad;

    // The shade over a window while a modal dialog is attached to it. `dim` stays without the fade when disabled.
    struct Dialogs {
      bool enabled = true;
      int durationMs = 250;
      AnimationCurve curve = tokenCurve(Tokens::springFade);
      // Unset: the scheme's scrim (rulebook 9.10).
      std::optional<double> dim;
      bool operator==(const Dialogs&) const = default;
    } dialogs;

    struct Border {
      std::string effect;
      bool enabled = true;
      int durationMs = 250;
      AnimationCurve curve = tokenCurve(Tokens::springFade);
      bool operator==(const Border&) const = default;
    } border;

    struct DimUnfocused {
      std::string effect;
      bool enabled = false;
      int durationMs = 250;
      AnimationCurve curve = tokenCurve(Tokens::springFade);
      double dim = 0.0;
      bool operator==(const DimUnfocused&) const = default;
    } dimUnfocused;

    struct Layers {
      std::string effect;
      bool enabled = false;
      int durationMs = 250;
      AnimationCurve curve = tokenCurve(Tokens::springFade);
      // Unmap; a configured curve drives it too.
      AnimationCurve hideCurve = tokenCurve(Tokens::springFadeOut);
      bool operator==(const Layers&) const = default;
    } layers;

    struct WindowsDrag {
      // Deform the window like an elastic sheet while it is dragged by the pointer.
      bool physics = false;
      // Spring sheet tuning (see view/drag_physics.h); the defaults are the
      // values the simulation shipped with.
      double stiffness = 36.0;
      double damping = 6.5;
      double coupling = 100.0;
      double pointerResponse = 2.0;
      double maxDisplacementPx = 200.0;
      double settleAfterPauseS = 0.25;
      bool operator==(const WindowsDrag&) const = default;
    } windowsDrag;

    // The preset an event names through `effect =` and whether the event is enabled. `effect` is null for slots
    // without a config event.
    struct EventEffect {
      const std::string* effect = nullptr;
      bool enabled = false;
    };
    [[nodiscard]] EventEffect eventEffect(AnimationEvent event) const {
      switch (event) {
      case AnimationEvent::WindowsIn:
        return {&windowsIn.effect, windowsIn.enabled};
      case AnimationEvent::WindowsOut:
        return {&windowsOut.effect, windowsOut.enabled};
      case AnimationEvent::WindowsMove:
        return {&windowsMove.effect, windowsMove.enabled};
      case AnimationEvent::Workspaces:
        return {&workspaces.effect, workspaces.enabled};
      case AnimationEvent::Overview:
        return {&overview.effect, overview.enabled};
      case AnimationEvent::Scratchpad:
        return {&scratchpad.effect, scratchpad.enabled};
      case AnimationEvent::Border:
        return {&border.effect, border.enabled};
      case AnimationEvent::DimUnfocused:
        return {&dimUnfocused.effect, dimUnfocused.enabled};
      case AnimationEvent::Layers:
        return {&layers.effect, layers.enabled};
      case AnimationEvent::Window:
      case AnimationEvent::Overlay:
      case AnimationEvent::BorderEffect:
      case AnimationEvent::Drag:
        return {};
      }
      return {};
    }

    bool operator==(const AnimationSettings&) const = default;
  };

  // The animation settings of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const AnimationSettings& animationSettings();

  // Whether anything may slide, scale, bounce or travel now; a no still allows a fade or a jump. What follows the
  // finger or the pointer one to one does not ask.
  [[nodiscard]] inline bool mayMove() {
    return animationSettings().enabled && !appearanceSettings().reduceMotion;
  }
  // Divides every event duration by animation.speed and speeds up every spring curve by the same factor.
  void applyAnimationSpeed(AnimationSettings& animation);
  // A rulebook spring (docs/design/rulebook.md 7.2) at animation.speed, scaled the way applyAnimationSpeed scales one.
  [[nodiscard]] inline SpringConfig motionSpring(const Tokens::Spring& token) {
    const double speed = animationSettings().speed;
    return {.damping = token.damping, .stiffness = token.stiffness * speed * speed};
  }

} // namespace andromeda
