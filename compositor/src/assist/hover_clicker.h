#pragma once

#include "chrome/hover_click.h"
#include "util/listener.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <utility>

struct wl_event_source;
struct wlr_surface;

namespace andromeda {

  class HoverRing;
  struct PolicyContext;

  // Joins HoverClick to the compositor: the pointer and what holds it, the panel's surface, the clicks and the ring.
  // It exists only while hover to click is on.
  class HoverClicker {
  public:
    explicit HoverClicker(const PolicyContext& context);
    ~HoverClicker();

    HoverClicker(const HoverClicker&) = delete;
    HoverClicker& operator=(const HoverClicker&) = delete;

    void configure(int delayMs);
    // Lets go of a running drag and tells the shell it is off.
    void stop();

    // The user moved the pointer; call it after the cursor moved.
    void pointerMoved();
    // The compositor moved it.
    void pointerWarped();
    // A pointer button, tablet tip or tablet button of `source`; its own clicks are ignored.
    void button(const void* source, uint32_t code, bool pressed);
    void touch(int32_t id, bool down);
    void hold(HoverHold hold, bool on);
    void setLocked(bool locked);
    // A device or the seat is gone: every hold ends elsewhere.
    void reset();

    void choose(HoverChoice choice);
    void togglePause();
    // The panel's surface; a rest on it clicks also while paused. Null, or its end, takes the panel away.
    void setPanel(wlr_surface* surface);
    // The client that named the panel is gone, and its pause and choice with it.
    void shellGone();

  private:
    static int onTimer(void* data);

    [[nodiscard]] bool onPanel() const;
    void forgetPanel();
    // Sends the clicks, then brings the shell, the ring and the timer up to date.
    void run(const HoverClick::Buttons& buttons);
    void publish();
    void schedule();
    void arm(uint64_t wake);
    void disarm();

    const PolicyContext& m_context;
    HoverClick m_hover;
    std::unique_ptr<HoverRing> m_ring;
    std::set<std::pair<const void*, uint32_t>> m_buttons; // held by hand
    std::set<int32_t> m_touches;
    wlr_surface* m_panel = nullptr;
    Listener m_panelDestroy;
    Listener m_panelUnmap;
    wl_event_source* m_timer = nullptr;
    std::optional<uint64_t> m_armed;
    bool m_sending = false;
  };

} // namespace andromeda
