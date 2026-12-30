#include "chrome/fps_overlay.h"

#include "core/color.h"
#include "core/render_device.h"
#include "output/frame_pace.h"
#include "output/output.h"
#include "output/screens.h"
#include "scene/text_buffer.h"
#include "settings/appearance_settings.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <wayland-server-core.h>

namespace {

  constexpr int kTickMs = 1000;
  constexpr int kMargin = 12;
  constexpr int kPadding = 8;
  constexpr int kStaleMs = 2000;

  std::string vrrLabel(const wlr_output& output) {
    if (output.adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED) {
      return "VRR on";
    }
    return output.adaptive_sync_supported ? "VRR off" : "no VRR";
  }

} // namespace

namespace andromeda {

  FpsBadge::FpsBadge(wl_event_loop* loop, wlr_scene_tree* window)
      : m_window(window), m_stale(wl_event_loop_add_timer(loop, onStale, this)) {}

  FpsBadge::~FpsBadge() {
    wl_event_source_remove(m_stale);
    if (m_node != nullptr) {
      wlr_scene_node_destroy(&m_node->node);
    }
  }

  bool FpsBadge::due(std::uint64_t nowNs) const { return m_drawnNs == 0 || nowNs - m_drawnNs >= FrameTimes::kSecond; }

  void FpsBadge::show(std::uint64_t nowNs, const FrameTimes& times, const wlr_output* output) {
    long rate = std::lround(times.rates(nowNs).now);
    if (rate <= 0) {
      // Too few frames in the last second to say: nothing before the first number, and 1 once a game crawls.
      if (m_node == nullptr) {
        return;
      }
      rate = 1;
    } else {
      m_drawnNs = nowNs; // the first real number after a pause does not wait
    }
    draw(rate, rasterScale(output));
    wl_event_source_timer_update(m_stale, kStaleMs);
  }

  int FpsBadge::onStale(void* data) {
    auto* self = static_cast<FpsBadge*>(data);
    self->draw(0, self->m_scale);
    return 0;
  }

  void FpsBadge::draw(long rate, double scale) {
    const auto& colors = colorSettings();
    const std::string markup = std::format("<span foreground='{}'>{} fps</span>", rgbaHex(colors.textPrimary), rate);
    if (markup != m_markup || scale != m_scale) {
      m_markup = markup;
      m_scale = scale;
      if (m_node != nullptr) {
        wlr_scene_node_destroy(&m_node->node);
      }
      m_node = addTextNode(
          m_window,
          renderTextBuffer({
              .markup = markup,
              .font = "monospace bold 11",
              .padding = kPadding,
              .scale = scale,
              .bgR = colors.background[0],
              .bgG = colors.background[1],
              .bgB = colors.background[2],
              .bgA = 0.75,
          })
      );
      if (m_node != nullptr) {
        wlr_scene_node_set_position(&m_node->node, kMargin, kMargin);
      }
    }
    // The window's surfaces may have been restacked since.
    if (m_node != nullptr) {
      wlr_scene_node_raise_to_top(&m_node->node);
    }
  }

  FpsOverlay::FpsOverlay(const RenderDevice& device, const Screens& screens, wlr_scene_tree* parent)
      : m_device(device), m_screens(screens), m_parent(parent) {}

  FpsOverlay::~FpsOverlay() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
  }

  void FpsOverlay::toggle() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
      m_timer = nullptr;
      if (m_tree != nullptr) {
        wlr_scene_node_destroy(&m_tree->node);
        m_tree = nullptr;
      }
      m_stats.clear();
      return;
    }
    m_timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_device.display()), onTick, this);
    wl_event_source_timer_update(m_timer, kTickMs);
    render();
  }

  void FpsOverlay::onPresent(wlr_output* output, const wlr_output_event_present& event) {
    if (!event.presented) {
      return;
    }
    Stats& stats = m_stats[output];
    const std::int64_t now = static_cast<std::int64_t>(event.when.tv_sec) * 1'000'000'000 + event.when.tv_nsec;
    if (stats.lastNs != 0) {
      const std::int64_t interval = now - stats.lastNs;
      stats.minIntervalNs = stats.minIntervalNs == 0 ? interval : std::min(stats.minIntervalNs, interval);
      stats.maxIntervalNs = std::max(stats.maxIntervalNs, interval);
    }
    stats.lastNs = now;
    ++stats.presents;
  }

  int FpsOverlay::onTick(void* data) {
    auto* self = static_cast<FpsOverlay*>(data);
    self->render();
    wl_event_source_timer_update(self->m_timer, kTickMs);
    return 0;
  }

  void FpsOverlay::render() {
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
    m_tree = wlr_scene_tree_create(m_parent);
    const auto& colors = colorSettings();

    for (const auto& output : m_screens.all()) {
      wlr_output* wlr = output->wlr();
      if (!wlr->enabled) {
        continue;
      }
      Stats stats = m_stats[wlr];
      m_stats[wlr] = Stats{.lastNs = stats.lastNs};

      std::string line = std::format("{}  {:.0f} Hz · {} fps · {}", wlr->name, wlr->refresh / 1000.0, stats.presents,
                                     vrrLabel(*wlr));
      if (stats.minIntervalNs > 0) {
        line += std::format("\nflip {:.1f}–{:.1f} ms", stats.minIntervalNs / 1e6, stats.maxIntervalNs / 1e6);
      }
      TextBufferResult rendered = renderTextBuffer({
          .markup = std::format("<span foreground='{}'>{}</span>", rgbaHex(colors.textPrimary), escapeMarkup(line)),
          .font = "monospace 10",
          .padding = kPadding,
          .scale = rasterScale(wlr),
          .bgR = colors.background[0],
          .bgG = colors.background[1],
          .bgB = colors.background[2],
          .bgA = 0.85,
      });
      const wlr_box box = output->usableArea();
      if (wlr_scene_buffer* buffer = addTextNode(m_tree, rendered); buffer != nullptr) {
        wlr_scene_node_set_position(
            &buffer->node, box.x + box.width - rendered.logicalWidth - kMargin, box.y + kMargin
        );
      }
    }
  }

} // namespace andromeda
