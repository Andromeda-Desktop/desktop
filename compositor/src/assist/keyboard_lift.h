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
  // higher by what its text cursor needs to stay above the keyboard's case. Unnamed, it does and costs nothing.
  class KeyboardLift final : public Animatable {
  public:
    explicit KeyboardLift(const PolicyContext& context);
    ~KeyboardLift() override;

    // `surface` null ends it; `area` is the case in surface coordinates.
    void set(wlr_surface* surface, const wlr_box& area);
    // The focus or the cursor rectangle changed.
    void update();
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
    Listener m_unmap;
    Listener m_destroy;
    KeyboardLiftRule m_rule;
    Ref<View> m_lifted;
    int m_reported = 0; // the lift the cursor's place was last reported with
    wl_event_source* m_timer = nullptr;
    bool m_watching = false;
  };

} // namespace andromeda
