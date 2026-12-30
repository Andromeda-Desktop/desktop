#pragma once

#include "assist/keyboard_lift_rule.h"
#include "core/animation.h"
#include "util/listener.h"
#include "util/tracked.h"

#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

struct wl_event_source;
struct wlr_surface;

namespace andromeda {

  struct PolicyContext;
  class View;

  // The on-screen keyboard the shell named. While it is mapped, the focused floating or fullscreen window is shown
  // higher or lower by what its text cursor needs to stay clear of the keyboard's case. Unnamed, it does and costs
  // nothing. With setRoom() it also says where the case rests, and Output takes that from the windows that fill a
  // place.
  class KeyboardLift final : public Animatable {
  public:
    explicit KeyboardLift(const PolicyContext& context);
    ~KeyboardLift() override;

    // `surface` null ends it; `area` is the case in surface coordinates.
    void set(wlr_surface* surface, const wlr_box& area);
    // Whether windows make room around the case, wherever it is.
    void setRoom(bool around);
    // The focus or the cursor rectangle changed.
    void update();
    // The case on `output`, in its coordinates, while windows make room for it. It is where the case was when it was
    // last named: asked once the layers are arranged, so a surface that moved in the same commit has its new place.
    [[nodiscard]] std::optional<wlr_box> settle(const Output& output);
    // Its exclusive zone makes room for tiled and maximised windows only (Output::floatingArea()).
    [[nodiscard]] const wlr_surface* surface() const { return m_surface; }

    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    // Each frame follows what no event reports here: a window moving, resizing, changing state, or the overview.
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override { return false; }
    [[nodiscard]] bool animatesOn(const Output*) const override { return false; }

  private:
    static int onTimer(void* data);
    void name(wlr_surface* surface);
    // The named surface's zone counts differently, so its output arranges again.
    static void rearrange(wlr_surface* surface);
    [[nodiscard]] std::optional<wlr_box> caseInLayout() const;
    [[nodiscard]] Output* output() const;
    // The window that fills its place on the screen but got no room: the case covers it.
    [[nodiscard]] bool covered(View& window) const;
    [[nodiscard]] View* focusedWindow() const;
    void follow(View& target, const wlr_box& area);
    // Reports the cursor's place again once a lift has come to rest.
    void report();
    void arm();
    // Frames are followed only while a keyboard is named or a window is still on its way down.
    void watch();

    const PolicyContext& m_context;
    wlr_surface* m_surface = nullptr;
    wlr_box m_case{};
    bool m_room = false;
    bool m_moved = false;           // named since the last settle()
    std::optional<wlr_box> m_rests; // output-local
    Listener m_unmap;
    Listener m_destroy;
    KeyboardLiftRule m_rule;
    Ref<View> m_lifted;
    int m_reported = 0; // the lift the cursor's place was last reported with
    wl_event_source* m_timer = nullptr;
    bool m_watching = false;
  };

} // namespace andromeda
