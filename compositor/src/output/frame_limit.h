#pragma once

#include "core/precise_timer.h"
#include "output/frame_pace.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <wayland-server-core.h>

struct wlr_buffer;
struct wlr_surface;

namespace andromeda {

  // The frame limit of one surface (FramePace). A client waits for its frame callback, for a free buffer or, without
  // either, for nothing. This holds the callback and the buffer of each frame until the next one may start. What the
  // display shows is untouched.
  class FrameLimit {
  public:
    // `shown` says whether anybody can see the window. A hidden one gets its buffers back and no word to draw: the
    // frame that shows it again says that.
    FrameLimit(wl_event_loop* loop, wlr_surface* surface, double framesPerSecond, std::function<bool()> shown);
    ~FrameLimit(); // gives everything back

    FrameLimit(const FrameLimit&) = delete;
    FrameLimit& operator=(const FrameLimit&) = delete;

    [[nodiscard]] double framesPerSecond() const { return m_framesPerSecond; }
    // In the surface's commit, for a new buffer.
    void frame(uint64_t nowNs, const FramePace::Display& display);
    // The surface is going away: there is nobody to answer.
    void surfaceDestroyed() { m_surface = nullptr; }

    // While one of these lives, wlr_surface_send_frame_done() skips the surfaces that have to wait. It costs nothing
    // while no window has a limit.
    class SkipHeld {
    public:
      SkipHeld();
      ~SkipHeld();
      SkipHeld(const SkipHeld&) = delete;
      SkipHeld& operator=(const SkipHeld&) = delete;
    };

  private:
    struct Held {
      uint64_t untilNs = 0;
      wlr_buffer* buffer = nullptr; // the compositor's side, which explicit sync releases with
      wlr_buffer* source = nullptr; // the client's, for one that was copied
    };

    static void onTimer(void* data);
    static void release(const Held& held);
    void arm();

    wlr_surface* m_surface;
    double m_framesPerSecond;
    FramePace m_pace;
    std::deque<Held> m_held; // oldest first
    wl_list m_callbacks;     // set aside while a SkipHeld lives
    std::function<bool()> m_shown;
    wl_event_loop* m_loop;
    PreciseTimer m_timer{onTimer, this};
  };

} // namespace andromeda
