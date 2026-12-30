#pragma once

#include <memory>

struct wlr_export_dmabuf_manager_v1;
struct wlr_ext_foreign_toplevel_list_v1;
struct wlr_ext_workspace_manager_v1;
struct wlr_foreign_toplevel_manager_v1;
struct wlr_gamma_control_manager_v1;
struct wlr_tearing_control_manager_v1;

namespace andromeda {

  class BackgroundEffectManager;
  class CommitTimingManager;
  class DskSurfaceManager;
  class FifoManager;

  // The protocol managers that serve clients of windows, screens, workspaces and layer surfaces.
  struct ClientProtocols {
    ClientProtocols();
    ~ClientProtocols();
    ClientProtocols(const ClientProtocols&) = delete;
    ClientProtocols& operator=(const ClientProtocols&) = delete;

    std::unique_ptr<DskSurfaceManager> dskSurfaces;
    std::unique_ptr<BackgroundEffectManager> backgroundEffects;
    std::unique_ptr<FifoManager> fifo;
    std::unique_ptr<CommitTimingManager> commitTiming;

    // Null until Server creates the globals.
    wlr_foreign_toplevel_manager_v1* foreignToplevels = nullptr;
    wlr_ext_foreign_toplevel_list_v1* extForeignToplevels = nullptr;
    wlr_export_dmabuf_manager_v1* exportDmabuf = nullptr;
    wlr_tearing_control_manager_v1* tearingControl = nullptr;
    wlr_ext_workspace_manager_v1* workspaces = nullptr;
    wlr_gamma_control_manager_v1* gamma = nullptr;
  };

} // namespace andromeda
