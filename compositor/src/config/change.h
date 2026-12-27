#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace andromeda {

  struct Config;

  // Sorted, unique names reached by retained keybinds, enabled hot corners, and gestures that run actions.
  [[nodiscard]] std::vector<std::string> configuredEffectActionRoots(const Config& config);

  // Which source sections a reload altered. Runtime effects are derived
  // separately because one section can invalidate several subsystems.
  struct ConfigChange {
    bool colors = false;
    bool appearance = false;
    bool animation = false;
    bool overview = false;
    bool hotCorners = false;
    bool gestures = false;
    bool screenCorners = false;
    bool layout = false;
    bool workspaces = false;
    bool general = false;
    bool drm = false;
    bool environment = false;
    bool events = false;
    bool input = false;
    bool keybinds = false;
    bool globalShortcuts = false;
    bool outputs = false;
    bool windowRules = false;
    bool layerRules = false;
    bool securityContextRules = false;
    bool scratchpads = false;
    bool workspaceRules = false;
    bool effects = false;

    [[nodiscard]] bool any() const {
      return colors
          || appearance
          || animation
          || overview
          || hotCorners
          || gestures
          || screenCorners
          || layout
          || workspaces
          || general
          || drm
          || environment
          || events
          || input
          || keybinds
          || globalShortcuts
          || outputs
          || windowRules
          || layerRules
          || securityContextRules
          || scratchpads
          || workspaceRules
          || effects;
    }

    // Comma-separated names of the sections that changed, empty when none did.
    [[nodiscard]] std::string summary() const;

    // What a first load reports: everything is new.
    [[nodiscard]] static ConfigChange everything();
    [[nodiscard]] static ConfigChange between(const Config& before, const Config& after);
  };

  // Runtime subsystems invalidated by a successful reload. These are effects,
  // not source sections: one source change can invalidate several consumers.
  struct ConfigEffects {
    bool outputState = false;
    // lid_close: only the lid hold decides again; enable choices and output state stay.
    bool lidHold = false;
    // Loads a profile and redraws; the output state stays.
    bool colorProfile = false;
    bool autoRotate = false;
    // Per-frame async presentation policy. This is separate from outputState
    // so a policy reload does not reapply modes, HDR, VRR, focus, or scale.
    bool tearingPolicy = false;
    // Per-output direct scanout policy. Reloading it only forces a fresh frame
    // on outputs whose resolved policy changed.
    bool directScanoutPolicy = false;
    bool workspaceInventory = false;
    bool workspaceLayout = false;
    bool sceneBlur = false;
    bool viewChrome = false;
    bool layerEffects = false;
    bool animation = false;
    bool input = false;
    bool zoom = false;
    // What an open overview does: re-read a new look in place, or close because its presentation is stale.
    enum class Overview : std::uint8_t { None, Look, Close } overview = Overview::None;
    bool effects = false;
    // Whether a modal dialog attaches to its parent: the global switch or a rule that may opt one out.
    bool dialogAttachment = false;
    bool screenCorners = false;

    [[nodiscard]] bool any() const {
      return outputState
          || lidHold
          || colorProfile
          || autoRotate
          || tearingPolicy
          || directScanoutPolicy
          || workspaceInventory
          || workspaceLayout
          || sceneBlur
          || viewChrome
          || layerEffects
          || animation
          || input
          || zoom
          || overview != Overview::None
          || effects
          || dialogAttachment
          || screenCorners;
    }

    [[nodiscard]] bool invalidatesOverview() const {
      return outputState || workspaceInventory || workspaceLayout || overview == Overview::Close;
    }

    [[nodiscard]] std::string summary() const;

    [[nodiscard]] static ConfigEffects everything();
    [[nodiscard]] static ConfigEffects between(const Config& before, const Config& after);
  };

  struct ConfigReloadResult {
    bool success = false;
    ConfigChange change;
    ConfigEffects effects;
  };

} // namespace andromeda
