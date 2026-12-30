#pragma once

#include "settings/output_settings.h"

#include <cstdint>
#include <ctime>
#include <optional>
#include <string_view>

struct wlr_box;
struct wlr_scene_node;
struct wlr_scene_tree;
struct wlr_surface;

namespace andromeda {

  class View;
  class WorkspaceGroup;

  struct FullscreenWindow {
    View* view;
    std::string_view app;
    bool game;
  };

  struct TearingWindow {
    View* view = nullptr;
    std::optional<bool> rule;
    bool asyncHint = false;
  };

  struct FocusedWindow {
    std::optional<HdrMode> hdr;
    std::optional<VrrMode> vrr;
    bool hdrFullscreen;
    bool vrrFullscreen;
    bool autoHdr; // only told when a window rule sets hdr
  };

  struct LatchWindow {
    uint64_t frames;
    bool ownsSurface;
  };

  struct WindowIdentity {
    std::string_view id;
    std::string_view app;
    std::string_view title;
  };

  struct WorkspaceReveal {
    wlr_scene_node* from;
    wlr_scene_node* to;
  };

  // What an output asks of the windows, workspaces and layer surfaces it shows, and tells them. It lives as long as its
  // output; the calls are direct, so an answer holds for the moment of the call.
  class OutputContent {
  public:
    OutputContent(const OutputContent&) = delete;
    OutputContent& operator=(const OutputContent&) = delete;
    virtual ~OutputContent() = default;

    // The group hangs under the output's scene roots: it opens after them and closes before them.
    virtual void openWorkspaces() = 0;
    virtual void closeWorkspaces() = 0;
    [[nodiscard]] virtual WorkspaceGroup* workspaceGroup() const = 0;

    [[nodiscard]] virtual bool hasFullscreen(const View* ignored) const = 0;
    [[nodiscard]] virtual bool hasFullscreenOnAnyWorkspace() const = 0;
    [[nodiscard]] virtual const View* fullscreenShowing() const = 0;
    // The active workspace's fullscreen window; a scratchpad does not count.
    [[nodiscard]] virtual std::optional<FullscreenWindow> activeFullscreen() const = 0;
    [[nodiscard]] virtual TearingWindow tearing() const = 0;
    // The window with keyboard focus, when it is on this output.
    [[nodiscard]] virtual std::optional<FocusedWindow> focused() const = 0;
    // The window whose picture asks for HDR: kept while it qualifies, looked for again when it does not.
    virtual void trackAutoHdr(bool on) = 0;
    [[nodiscard]] virtual bool autoHdrHeld() const = 0;

    // Returns what the on-screen keyboard took from the bottom of `usableArea`.
    virtual int arrangeLayer(wlr_scene_tree* tree, const wlr_box* fullArea, wlr_box* usableArea, bool exclusive) = 0;
    virtual void layersArranged() = 0;
    virtual void usableAreaChanged() = 0;
    // The milliseconds until the next poll, 0 for none.
    virtual int pollBackdrops() = 0;
    [[nodiscard]] virtual bool showsNothing() const = 0;

    virtual void flushArrange() = 0;
    virtual void refreshReveal() = 0;
    [[nodiscard]] virtual std::optional<WorkspaceReveal> reveal() const = 0;
    virtual void abandonReveal() = 0;
    virtual void sendSlideFrameDone(timespec* now) const = 0;

    // Nothing when no window may tear here.
    [[nodiscard]] virtual std::optional<LatchWindow> latchWindow(wlr_surface* surface) const = 0;
    [[nodiscard]] virtual WindowIdentity identityOf(wlr_surface* surface) const = 0;
    // Whether the surface says it shows a video or a game, or its window is fullscreen here.
    [[nodiscard]] virtual bool showsVideoOrFills(wlr_surface* surface) const = 0;

    virtual void scaleChanged() = 0;
    virtual void outputReturned() = 0;

  protected:
    OutputContent() = default;
  };

} // namespace andromeda
