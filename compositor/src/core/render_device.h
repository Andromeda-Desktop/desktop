#pragma once

struct wl_display;
struct wlr_allocator;
struct wlr_renderer;
struct wlr_session;

namespace andromeda {

  // The display connection, the login session and what draws. A GPU reset replaces the renderer and the allocator while
  // windows and outputs live, so ask here each time and never keep either.
  class RenderDevice {
  public:
    RenderDevice() = default;
    RenderDevice(const RenderDevice&) = delete;
    RenderDevice& operator=(const RenderDevice&) = delete;

    [[nodiscard]] wl_display* display() const { return m_display; }
    // Null in a nested compositor and once the display goes.
    [[nodiscard]] wlr_session* session() const { return m_session; }
    [[nodiscard]] wlr_renderer* renderer() const { return m_renderer; }
    [[nodiscard]] wlr_allocator* allocator() const { return m_allocator; }

    void setDisplay(wl_display* display) { m_display = display; }
    void setSession(wlr_session* session) { m_session = session; }
    void setRenderer(wlr_renderer* renderer) { m_renderer = renderer; }
    void setAllocator(wlr_allocator* allocator) { m_allocator = allocator; }

  private:
    wl_display* m_display = nullptr;
    wlr_session* m_session = nullptr;
    wlr_renderer* m_renderer = nullptr;
    wlr_allocator* m_allocator = nullptr;
  };

} // namespace andromeda
