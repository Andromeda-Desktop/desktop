#pragma once

#include "settings/keybind_parse.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace andromeda {

  // Which X11 windows are drawn at the display's physical resolution on a scaled output.
  enum class XwaylandResolution : uint8_t { Off, On, Games };

  struct ScreenCastSettings {
    // Allow target-changing actions immediately. By default, the first such
    // action during a share requires explicit confirmation.
    bool disableDynamicConfirmation = false;
    bool operator==(const ScreenCastSettings&) const = default;
  };

  struct GeneralSettings {
    std::vector<std::string> autostart;
    // Symbolic `Mod` in keybinds. Unset preserves the runtime default:
    // Super on DRM, Alt when running nested.
    std::optional<ModifierKey> modKey;
    // Start wlroots' Xwayland server (lazily) for X11 app support. Requires restart.
    bool xwayland = true;
    // Present outputs to X11 clients at their physical resolution, so they render at native size instead of being
    // upscaled on scaled outputs. Games: only from the first game or game launcher on, and only a game that covers its
    // output is drawn that way; every other X11 window keeps its size. Requires restart.
    XwaylandResolution xwaylandNativeResolution = XwaylandResolution::Games;
    // Run an XSETTINGS manager in Xwayland that announces the X screen scale and cursor theme. Requires restart.
    bool xwaylandXsettings = true;
    // Honor activation requests by focusing and revealing the target window.
    bool focusOnActivate = false;
    // Hang a modal dialog on its parent's frame, so it follows the parent and holds its input.
    bool attachModalDialogs = true;
    // Honor maximized state restored by a client while its window opens.
    bool honorRestoredMaximize = false;
    // Slow frames write a stall report with the main thread's stack and the GPU tasks' kernel stacks.
    bool developerDiagnostics = false;
    // Let app units with no mapped window freeze when hidden long on battery (docs/qos.md §3, T3).
    bool freezeBackgroundApps = false;
    // In power saver on battery, freeze every app hidden long (T3), not only windowless ones (docs/qos.md §3).
    bool freezeHiddenApps = true;
    // Hidden apps drop to lower CPU tiers (docs/qos.md §3); off keeps every app at the visible tier unless its own
    // qos rule or a system-health hold says otherwise.
    bool optimizeBackgroundApps = true;
    bool operator==(const GeneralSettings&) const = default;
  };

  struct EnvironmentSettings {
    // Ordered NAME=value pairs exported to the compositor and the native session's systemd user manager.
    std::vector<std::pair<std::string, std::string>> variables;
    bool operator==(const EnvironmentSettings&) const = default;
  };

  struct EventSettings {
    std::string lidClose;
    std::string lidOpen;
    bool operator==(const EventSettings&) const = default;
  };

  // A [global_shortcuts] chord; `useMod` resolves to general.modKey when matched, as in keybinds.
  struct GlobalShortcutChord {
    uint32_t modifiers = 0;
    bool useMod = false;
    uint32_t keysym = 0;
    bool operator==(const GlobalShortcutChord&) const = default;
  };

  // The general settings of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const GeneralSettings& generalSettings();

  // The event settings of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const EventSettings& eventSettings();

} // namespace andromeda
