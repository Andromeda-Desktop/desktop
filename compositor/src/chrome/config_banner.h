#pragma once

#include "scene/surface_shadow.h"

#include <string>
#include <vector>

struct wl_event_source;
struct wlr_scene_tree;

namespace andromeda {
  struct ConfigDiagnostic;
  class RenderDevice;
  class Screens;

  // Configuration diagnostics panel, drawn with the same chrome as the
  // session-quit confirmation: shadow, severity-colored
  // border, rounded background. Errors stay up, warnings auto-hide.
  // The dsk_shell_v1 action that hands the diagnostics to the shell: "config-diagnostics", then one
  // "<error|warning> <location>: <message>" line per diagnostic after a space, lines joined by newlines.
  [[nodiscard]] std::string configDiagnosticsAction(const std::vector<ConfigDiagnostic>& diagnostics);

  class ConfigBanner {
  public:
    ConfigBanner(const RenderDevice& device, const Screens& screens, wlr_scene_tree* parent);
    ~ConfigBanner();

    ConfigBanner(const ConfigBanner&) = delete;
    ConfigBanner& operator=(const ConfigBanner&) = delete;

    void show(const std::vector<ConfigDiagnostic>& diagnostics);
    void hide();
    [[nodiscard]] bool visible() const { return m_tree != nullptr; }
    void relayout();

  private:
    void render(const std::vector<ConfigDiagnostic>& diagnostics);

    const RenderDevice& m_device;
    const Screens& m_screens;
    wlr_scene_tree* m_parent;
    wlr_scene_tree* m_tree = nullptr;
    SurfaceShadow m_shadow;
    wl_event_source* m_hideTimer = nullptr;
    std::vector<ConfigDiagnostic> m_lastDiagnostics;
    bool m_persistent = false; // true when errors present
  };

} // namespace andromeda
