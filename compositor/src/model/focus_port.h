#pragma once

#include <cstdint>

struct wlr_seat;
struct wlr_surface;

namespace andromeda {

  class LayerSurface;
  class Output;
  class View;

  // Why focus is moving. The reason decides whether the layout scrolls to reveal the newly focused window, which is not
  // something the focus mechanism can infer: an interactive grab must not scroll (the tile is about to move and a
  // reveal would shift the grab offsets under the pointer), and a hover has a configurable limit on how far it may
  // scroll before it declines to focus at all.
  enum class FocusReason : uint8_t {
    Directional,  // window-focus-* keybinds, focus-adjacent after close
    PointerPress, // plain click-to-focus
    PointerHover, // follows_mouse enter
    PointerScene, // follows_mouse = "always": a scene change left another window under a stationary pointer
    Grab,         // Mod+drag / Mod+resize start
    DragDrop,     // tile/float drag finished
    Gesture,      // touchpad pan finished: the gesture already placed the strip
    Startup,      // map, setFloating, refocus fallback
    XdgActivation,
    ForeignActivation,
  };

  // Bypass delivers a keyboard enter through an active keyboard grab instead of letting the grab swallow it.
  enum class KeyboardGrab : uint8_t { Respect, Bypass };

  // What windows, workspaces and layer surfaces ask of keyboard focus. FocusManager implements it; the calls are
  // direct, so focus has moved when they return.
  class FocusPort {
  public:
    FocusPort(const FocusPort&) = delete;
    FocusPort& operator=(const FocusPort&) = delete;

    virtual void focusView(View* view, FocusReason reason) = 0;
    // Reconcile focus after infrastructure changes. A still-valid keyboard
    // focus owner stays authoritative; otherwise focus returns to the window a
    // layer surface took it from, or to a visible scratchpad that held it last,
    // or the pointer output supplies a workspace fallback.
    virtual void refocus() = 0;
    // Reconcile focus on `preferred`, keeping a visible scratchpad focused.
    // Workspace transitions use this overload; otherwise it delegates to
    // refocusExplicit.
    virtual void refocus(Output* preferred) = 0;
    // Give focus back after windows returned to a screen that came back.
    virtual void refocusAfterReplug() = 0;
    // Drop activation, focus ring, and foreign-activated on every mapped view
    // except `except`.
    virtual void deactivateViews(View* except) = 0;
    // deactivateViews plus a keyboard clear: nothing focused, pointer untouched.
    virtual void clearKeyboardFocus() = 0;
    // A layer surface is about to get the keyboard: refocus() gives it back to the window that has it now.
    virtual void layerTakesSeat() = 0;
    virtual void xwaylandHintsChanged(View* view) = 0;
    // Sends the keyboard to `surface` without choosing a window.
    virtual void enterKeyboard(wlr_surface* surface, KeyboardGrab grab) = 0;

    // The surface clients see the keyboard on, or null.
    [[nodiscard]] virtual wlr_surface* focusedSurface() const = 0;
    // For a surface that takes the keyboard: it ends or keeps the seat's grabs itself.
    [[nodiscard]] virtual wlr_seat* seat() const = 0;
    // The layer surface holding exclusive keyboard focus, if any. While one
    // exists it owns the seat and views only get chrome, not the keyboard.
    [[nodiscard]] virtual LayerSurface* exclusiveKeyboardLayer() const = 0;
    virtual void focusExclusiveLayer() = 0;
    // Hit-test the scene. Returns the view under the point, or nullptr with `layer` set when a layer surface is there
    // instead. `surface` receives the wlr_surface under the point in either case, with `sx`/`sy` surface-local.
    virtual View* viewAt(double lx, double ly, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer) = 0;

  protected:
    FocusPort() = default;
    ~FocusPort() = default;
  };

} // namespace andromeda
