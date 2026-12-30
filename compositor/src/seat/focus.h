#pragma once

#include "model/focus_port.h"
#include "settings/ssd_frame_geometry.h"
#include "util/tracked.h"

#include <cstdint>
#include <optional>

namespace andromeda {

  struct PolicyContext;
  class Workspace;

  struct SsdFrameHit {
    View* view = nullptr;
    SsdFramePart part = SsdFramePart::None;
    uint32_t edges = 0;
  };

  // Who holds keyboard focus, and everything that has to change when that moves. Focus is not one piece of state. It is
  // the seat's keyboard focus, the activation flag each client reads, the focus ring, the foreign-toplevel activation
  // other clients see, the workspace's own idea of its focused view, and the registry's recency order: all of which
  // have to agree. Every method here exists to keep them agreeing through one kind of transition. Layer-shell surfaces
  // and the overview can both take the seat away. When they hold it, focus still tracks internally so it can be
  // replayed on release; the difference is whether the keyboard enter is sent now or deferred.
  class FocusManager final : public FocusPort {
  public:
    explicit FocusManager(const PolicyContext& context) : m_context(context) {}

    void focusView(View* view, FocusReason reason) override;
    void refocus() override;
    void refocus(Output* preferred) override;
    void deactivateViews(View* except) override;
    void clearKeyboardFocus() override;
    void layerTakesSeat() override;
    void xwaylandHintsChanged(View* view) override;
    void enterKeyboard(wlr_surface* surface, KeyboardGrab grab) override;
    [[nodiscard]] wlr_surface* focusedSurface() const override;
    [[nodiscard]] wlr_seat* seat() const override;
    [[nodiscard]] LayerSurface* exclusiveKeyboardLayer() const override;
    void focusExclusiveLayer() override;
    View* viewAt(double lx, double ly, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer) override;

    // A data-device drag suppresses seat keyboard enters while its grab is
    // active. Replay the view whose activation chrome already won once that
    // grab ends, without choosing a new focus target.
    void restoreActivatedViewKeyboardFocus();

    // Deliberately select a fallback on `preferred`. Explicit focus actions use
    // this overload, including with null when no output is available.
    void refocusExplicit(Output* preferred);
    // refocus() for an output that left with the focused window: remembers the window and the one that took over.
    void refocusAfterUnplug();
    // refocus() once displaced windows are back: a remembered window that shows again gets the keyboard back, unless
    // focus moved in the meantime.
    void refocusAfterReplug() override;

    // Keyboard *and* pointer clear, for a session lock taking the seat away
    // entirely.
    void clearNormalFocus();
    // The window the shell asked to focus while the session was locked (the lock screen's media card opens its
    // player); unlock focuses it instead of the previous focus. Null when none asked or it unmapped.
    [[nodiscard]] View* takeUnlockFocus();

    // The window frame part under the point, if the scene has one there.
    [[nodiscard]] std::optional<SsdFrameHit> ssdFrameAt(double lx, double ly) const;

  private:
    View* sceneViewAt(double lx, double ly, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer);
    [[nodiscard]] bool retainCurrentKeyboardFocus();
    void refocusFallback(Output* preferred);
    void selectOn(Output* preferred);
    [[nodiscard]] static bool canTakeBack(View& view);

    const PolicyContext& m_context;
    // The last raise decision focusView made. retainCurrentKeyboardFocus replays it, so a focus kept through a
    // popup grab or a seat handoff restacks exactly as the transition that selected the view did.
    bool m_lastRaise = true;
    Ref<View> m_unlockFocus;
    Ref<View> m_unpluggedFocus;
    Ref<View> m_unplugStandIn;
    // The window layer surfaces give the keyboard back to; a focus or a clear meanwhile replaces it.
    Ref<View> m_layerReturn;
  };

  // The pointer output's active workspace: the target of explicit workspace and
  // layout actions, which intentionally follow the pointer.
  Workspace* activeWorkspace(const PolicyContext& context);

  // The view holding the seat's keyboard focus, if any.
  View* seatFocusedWindow(const PolicyContext& context);

  // Scratchpad focus follows the seat, not the pointer-selected output. A
  // cursor on another monitor must not expose that monitor's remembered
  // workspace focus to window-relative actions.
  View* focusedScratchpadWindow(const PolicyContext& context);

  // Whether a detached scratchpad owns the seat: its window holds the keyboard,
  // or no window does while a scratchpad is active on the pointer output.
  bool scratchpadHoldsFocus(const PolicyContext& context);

  // The window window-relative actions act on: the seat's focused view, else
  // none while a scratchpad holds the seat (the pointer output's remembered
  // focus must not leak), else the active workspace's remembered focus. A
  // layer surface or the overview borrowing the keyboard leaves the answer on
  // that remembered focus.
  View* focusedWindow(const PolicyContext& context);

} // namespace andromeda
