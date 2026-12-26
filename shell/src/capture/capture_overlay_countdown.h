#pragma once

#include "capture/capture_bar.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class CountdownRing;
class LayerSurface;
class Node;
class RenderContext;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;
struct wl_output;
struct wl_surface;

namespace capture {

  // The round timer between choosing and taking, at the bottom of a screen. Escape or a click on it stops it.
  class CaptureCountdown {
  public:
    // Each runs from the event loop, so it may destroy the countdown.
    struct Callbacks {
      // The countdown has left the screen: what is under it can be captured.
      std::function<void()> done;
      std::function<void()> cancel;
    };

    CaptureCountdown(
        WaylandConnection& wayland, RenderContext& renderContext, wl_output* output, std::uint8_t seconds,
        float uiScale, BottomTaken bottomTaken, Callbacks callbacks
    );
    ~CaptureCountdown();
    CaptureCountdown(const CaptureCountdown&) = delete;
    CaptureCountdown& operator=(const CaptureCountdown&) = delete;

    [[nodiscard]] bool ownsSurface(const wl_surface* surface) const noexcept;
    bool onPointerEvent(const PointerEvent& event);
    bool onKeyboardEvent(const KeyboardEvent& event);
    // Moves to another screen when its own is gone.
    void onOutputChange();

  private:
    void createSurface(wl_output* output);
    [[nodiscard]] std::int32_t bottomMargin() const;
    void prepare();
    void tick();
    void cancel();

    WaylandConnection& m_wayland;
    RenderContext& m_renderContext;
    wl_output* m_output = nullptr;
    Callbacks m_callbacks;
    std::uint8_t m_seconds = 0;
    std::uint8_t m_left = 0;
    float m_uiScale = 1.0F;
    BottomTaken m_bottomTaken;

    std::unique_ptr<LayerSurface> m_surface;
    AnimationManager m_animations;
    InputDispatcher m_input;
    std::unique_ptr<Node> m_root;
    CountdownRing* m_ring = nullptr;
    Timer m_timer;
    bool m_done = false;
    bool m_reported = false;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace capture
