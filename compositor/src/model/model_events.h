#pragma once

#include <optional>
#include <string>
#include <string_view>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_output;
struct wlr_xdg_toplevel;

namespace andromeda {

  class LayerSurface;
  class Output;
  class View;
  class WorkspaceGroup;
  struct ResolvedWindowRule;

  // What windows, screens, workspaces and layer surfaces report. Server implements it: IPC, the session file and the
  // waiting replies follow from it. The four list changes are coalesced, so many in one frame send one event.
  class ModelEvents {
  public:
    ModelEvents(const ModelEvents&) = delete;
    ModelEvents& operator=(const ModelEvents&) = delete;

    // A change that crash restore ignores (a title) passes false, so it does not rewrite session.json.
    virtual void windowsChanged(bool sessionChanged) = 0;
    void windowsChanged() { windowsChanged(true); }
    // Layout mode, activation, names and membership.
    virtual void workspacesChanged() = 0;
    virtual void layersChanged() = 0;
    virtual void outputsChanged() = 0;

    // `group` slides, or its slide ended. `nowMsec` is the animation clock of the frame.
    virtual void workspaceSlid(const WorkspaceGroup& group, double nowMsec) = 0;
    // An output starts a frame shown at `nowMsec`: one pass of the animation loop in one scene update, then the
    // finished pictures go. Reports whether anything is still animating.
    virtual bool tickAnimations(double nowMsec) = 0;
    virtual void outputFrameEnded(const Output& output) = 0;
    // Configured output work ended on an output.
    virtual void configuredWorkEnded() = 0;
    // A hidden window's commit draws no frame, yet it can answer the last configure a settle waits for.
    virtual void viewCommitted() = 0;
    // A settle input cleared without a commit or a frame.
    virtual void settleInputCleared() = 0;
    // A window whose changes an agent reads changed.
    virtual void observedWindowChanged(const View& view) = 0;
    // The programs a busy GL context held back are compiled: windows take them and the padding their rings need.
    virtual void effectProgramsReady() = 0;

    // A layer surface mapped: the shell drew its first frame, so every input device may start.
    virtual void layerSurfaceMapped() = 0;
    // An output shows this session's first picture, so the pointers may start.
    virtual void firstPictureShown() = 0;
    // The login screen's last picture no longer covers an output.
    virtual void loginPictureLeft() = 0;
    // Destroys `layerSurface` and arranges the layers of `output`.
    virtual void removeLayerSurface(LayerSurface* layerSurface, wlr_output* output) = 0;
    // A sandboxed app's last surface awaiting layer-shell access is gone.
    virtual void layerShellRequestGone(const std::string& app) = 0;
    // Destroys `view`.
    virtual void removeView(View* view) = 0;
    // Records where the session window of `toplevel` is before it unmaps.
    virtual void xdgSessionWindowUnmapping(wlr_xdg_toplevel* toplevel) = 0;
    // Reconcile existing client inhibitors after a window's rule or the user's override changes.
    virtual void refreshKeyboardShortcutsInhibitors() = 0;

    // Busy cursor of a pending launch (rulebook §10): ends when the window maps, or after 5 s.
    // Returns the launch icon's box when the launch had icon feedback (rulebook P15: the window grows from it).
    // windowAppId names the window in the launch-time log when the launch had no app id hint.
    virtual std::optional<wlr_box>
    endLaunchBusy(const std::optional<std::string>& token, std::string_view windowAppId) = 0;
    // Applies a pending pre-crash placement for `appId`; `consume` drops it once the view maps (docs/resilience.md §5).
    virtual void applyRestorePlacement(std::string_view appId, ResolvedWindowRule& rule, bool consume) = 0;
    // Applies the placement xdg_session_v1.restore_toplevel asked for `toplevel`; `consume` drops it once it maps.
    virtual void applyXdgSessionPlacement(wlr_xdg_toplevel* toplevel, ResolvedWindowRule& rule, bool consume) = 0;
    virtual void spawn(const char* command, const char* description, bool withActivationToken) = 0;

  protected:
    ModelEvents() = default;
    ~ModelEvents() = default;
  };

} // namespace andromeda
