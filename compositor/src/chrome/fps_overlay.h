#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

struct wl_event_loop;
struct wl_event_source;
struct wlr_output;
struct wlr_output_event_present;
struct wlr_scene_buffer;
struct wlr_scene_tree;

namespace andromeda {
  class FrameTimes;
  class RenderDevice;
  class Screens;

  // A window's frame rate in its corner, redrawn by its frames at most once a second; 0 after two seconds without one.
  class FpsBadge {
  public:
    FpsBadge(wl_event_loop* loop, wlr_scene_tree* window);
    ~FpsBadge();

    FpsBadge(const FpsBadge&) = delete;
    FpsBadge& operator=(const FpsBadge&) = delete;

    [[nodiscard]] bool due(std::uint64_t nowNs) const;
    void show(std::uint64_t nowNs, const FrameTimes& times, const wlr_output* output);

  private:
    static int onStale(void* data);
    void draw(long rate, double scale);

    wlr_scene_tree* m_window;
    wl_event_source* m_stale;
    wlr_scene_buffer* m_node = nullptr;
    std::uint64_t m_drawnNs = 0;
    std::string m_markup; // what the node shows, at m_scale
    double m_scale = 0.0;
  };

  // Per-output readout in the top-right corner of the usable area (below a bar): the mode's refresh rate, frames actually presented in the last
  // second, the shortest and longest flip interval, and adaptive-sync state. Counts present events, so with VRR on
  // the flip rate is the panel's refresh rate down to its minimum. Redrawing once a second adds one frame per second.
  class FpsOverlay {
  public:
    FpsOverlay(const RenderDevice& device, const Screens& screens, wlr_scene_tree* parent);
    ~FpsOverlay();

    FpsOverlay(const FpsOverlay&) = delete;
    FpsOverlay& operator=(const FpsOverlay&) = delete;

    void toggle();
    [[nodiscard]] bool visible() const { return m_timer != nullptr; }
    void onPresent(wlr_output* output, const wlr_output_event_present& event);

  private:
    struct Stats {
      std::uint32_t presents = 0;
      std::int64_t lastNs = 0;
      std::int64_t minIntervalNs = 0;
      std::int64_t maxIntervalNs = 0;
    };

    static int onTick(void* data);
    void render();

    const RenderDevice& m_device;
    const Screens& m_screens;
    wlr_scene_tree* m_parent;
    wlr_scene_tree* m_tree = nullptr;
    wl_event_source* m_timer = nullptr;
    std::unordered_map<wlr_output*, Stats> m_stats;
  };

} // namespace andromeda
