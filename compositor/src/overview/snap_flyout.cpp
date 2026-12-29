#include "overview/snap_flyout.h"

#include "chrome/glass_panel.h"
#include "core/animation.h"
#include "core/animation_loop.h"
#include "core/color.h"
#include "design_tokens.h"
#include "output/output.h"
#include "output/screens.h"
#include "policy/policy_context.h"
#include "settings/animation_settings.h"
#include "settings/appearance_settings.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace andromeda {
  namespace {
    // Board desktop-layouts.html section 3: a popover holding prototype SNAP_LAYOUTS as 3 x 2 minis of a 16:10 screen.
    constexpr int kColumns = 3;

    std::array<float, 4> token(std::uint32_t value) {
      std::array<float, 4> color{};
      premultiplied(color.data(), tokenColor(value), 1.0F);
      return color;
    }

    bool holds(const wlr_box& box, double x, double y) {
      return x >= box.x && y >= box.y && x < box.x + box.width && y < box.y + box.height;
    }

  } // namespace

  SnapFlyout::SnapFlyout(const PolicyContext& context, wlr_scene_tree* parent)
      : m_context(context), m_tree(wlr_scene_tree_create(parent)) {
    m_context.model.animation.add(*this);
    if (m_tree == nullptr) {
      return;
    }
    wlr_scene_node_set_enabled(&m_tree->node, false);
    m_panel = std::make_unique<GlassPanel>(m_tree, glass::Role::Panel);
    for (size_t layout = 0; layout < kSnapLayouts; ++layout) {
      for (size_t zone = 0; zone < snapLayoutZones(layout); ++zone) {
        m_zoneRects.push_back(wlr_scene_rect_create(m_tree, 1, 1, std::array<float, 4>{}.data()));
      }
    }
    m_zoneFill.resize(m_zoneRects.size());
  }

  // The scene owns the tree and frees it with the rest of the chrome at teardown.
  SnapFlyout::~SnapFlyout() { m_context.model.animation.remove(*this); }

  void SnapFlyout::open(View& view, int x, int y, const wlr_box& bounds, bool keyboard) {
    if (m_tree == nullptr) {
      return;
    }
    m_view = Ref<View>(&view);
    const int pad = scaledChrome(Tokens::componentSnapFlyoutPadding);
    const int gap = scaledChrome(Tokens::componentSnapFlyoutGap);
    const int zoneGap = scaledChrome(Tokens::componentSnapFlyoutZoneGap);
    const int miniW = scaledChrome(Tokens::componentSnapFlyoutMiniWidth);
    const int miniH = scaledChrome(Tokens::componentSnapFlyoutMiniHeight);
    const int rows = (static_cast<int>(kSnapLayouts) + kColumns - 1) / kColumns;
    const int width = 2 * pad + kColumns * miniW + (kColumns - 1) * gap;
    const int height = 2 * pad + rows * miniH + (rows - 1) * gap;
    const int left = std::clamp(x - width / 2, bounds.x, std::max(bounds.x, bounds.x + bounds.width - width));
    const int top = std::clamp(y, bounds.y, std::max(bounds.y, bounds.y + bounds.height - height));
    const wlr_box box{left, top, width, height};
    if (!wlr_box_equal(&box, &m_box)) {
      m_grow.close(false);
    }
    m_box = box;
    for (size_t layout = 0; layout < kSnapLayouts; ++layout) {
      const int column = static_cast<int>(layout) % kColumns;
      const int row = static_cast<int>(layout) / kColumns;
      Mini& mini = m_minis[layout];
      mini.box = {left + pad + column * (miniW + gap), top + pad + row * (miniH + gap), miniW, miniH};
      mini.zones.clear();
      for (size_t zone = 0; zone < snapLayoutZones(layout); ++zone) {
        const SnapZone id{.layout = static_cast<uint8_t>(layout), .zone = static_cast<uint8_t>(zone)};
        mini.zones.emplace_back(id, snapZoneBox(mini.box, id, zoneGap));
      }
    }
    m_open = true;
    m_lit = keyboard ? std::optional<SnapZone>(SnapZone{}) : std::nullopt;
    if (!m_grow.shown()) {
      m_panel->open(
          m_context.model.screens.at(m_box.x + m_box.width / 2.0, m_box.y + m_box.height / 2.0), m_box, [this] {
            retargetZones(false);
            draw();
            scheduleFrame();
          }
      );
    }
    retargetZones(m_grow.shown());
    // It grows from its top centre, under the button that opened it.
    m_grow.setAnchor(m_box.x + m_box.width / 2.0, m_box.y);
    m_grow.open();
    wlr_scene_node_raise_to_top(&m_tree->node);
    wlr_scene_node_set_enabled(&m_tree->node, true);
    draw();
    scheduleFrame();
  }

  void SnapFlyout::close(bool animate) {
    m_open = false;
    m_lit.reset();
    m_view = Ref<View>();
    if (m_tree == nullptr) {
      return;
    }
    m_grow.close(animate);
    if (!m_grow.shown()) {
      wlr_scene_node_set_enabled(&m_tree->node, false);
      return;
    }
    scheduleFrame();
  }

  void SnapFlyout::scheduleFrame() {
    for (const auto& output : m_context.model.screens.all()) {
      if (shownOn(*output)) {
        output->requestFrame();
      }
    }
  }

  bool SnapFlyout::shownOn(const Output& output) const {
    // The sheet's own output can be gone, and a fade must still finish: any output may tick it then.
    return output.overlaps(m_box) || std::ranges::none_of(m_context.model.screens.all(), [this](const auto& other) {
             return other->overlaps(m_box);
           });
  }

  void SnapFlyout::retargetZones(bool animate) {
    if (m_panel == nullptr) {
      return;
    }
    const auto& scheme = m_panel->ink() == glass::Ink::Black ? Tokens::schemeLight : Tokens::schemeDark;
    const bool springs = animate && animationSettings().enabled;
    size_t index = 0;
    for (const Mini& mini : m_minis) {
      for (const auto& entry : mini.zones) {
        const SnapZone zone = entry.first;
        if (index >= m_zoneFill.size()) {
          return;
        }
        // The lit zone in accent, its layout's other zones fill_3, every other zone fill_2.
        const bool lit = m_lit == zone;
        const bool sameLayout = m_lit.has_value() && m_lit->layout == zone.layout;
        const auto color = lit ? token(scheme.accent) : sameLayout ? token(scheme.fill3) : token(scheme.fill2);
        auto& fill = m_zoneFill[index++];
        // P3: a fill rises on fade_out (quick) and falls back on fade (slower), so a quick pass does not flicker.
        const bool rising = lit || sameLayout;
        const auto& spring = rising ? Tokens::springFadeOut : Tokens::springFade;
        for (size_t channel = 0; channel < fill.size(); ++channel) {
          if (springs) {
            if (fill[channel].target() != color[channel]) {
              fill[channel].steerSpring(color[channel], motionSpring(spring));
            }
          } else {
            fill[channel].snap(color[channel]);
          }
        }
      }
    }
  }

  bool SnapFlyout::tickAnimations(double nowMsec) {
    bool moved = m_grow.tick(nowMsec);
    for (auto& fill : m_zoneFill) {
      for (auto& channel : fill) {
        if (channel.tick(nowMsec)) {
          moved = true;
          static_cast<void>(channel.finishSpringTail(255.0));
        }
      }
    }
    if (m_tree != nullptr && !m_grow.shown()) {
      wlr_scene_node_set_enabled(&m_tree->node, false);
      for (auto& fill : m_zoneFill) {
        for (auto& channel : fill) {
          channel.snap(channel.target());
        }
      }
    } else if (moved) {
      draw();
    }
    return hasActiveAnimations();
  }

  bool SnapFlyout::hasActiveAnimations() const {
    return m_grow.animating() || std::ranges::any_of(m_zoneFill, [](const auto& fill) {
             return std::ranges::any_of(fill, [](const AnimatedValue& channel) { return channel.animating(); });
           });
  }

  bool SnapFlyout::animatesOn(const Output* output) const {
    return output != nullptr && hasActiveAnimations() && shownOn(*output);
  }

  void SnapFlyout::draw() {
    const float opacity = m_grow.opacity();
    const double ui = appearanceSettings().uiScale;
    if (m_panel != nullptr) {
      m_panel->place(m_grow.apply(m_box), scaledRadius(Tokens::componentSnapFlyoutRadius, ui), opacity);
    }
    const int zoneRadius = scaledRadius(Tokens::componentSnapFlyoutZoneRadius, ui);
    size_t index = 0;
    for (const Mini& mini : m_minis) {
      for (const auto& [zone, box] : mini.zones) {
        wlr_scene_rect* rect = index < m_zoneRects.size() ? m_zoneRects[index] : nullptr;
        ++index;
        if (rect == nullptr) {
          continue;
        }
        const wlr_box placed = m_grow.apply(box);
        wlr_scene_node_set_position(&rect->node, placed.x, placed.y);
        wlr_scene_rect_set_size(rect, placed.width, placed.height);
        wlr_scene_rect_set_corner_radius(rect, zoneRadius);
        const auto& fill = m_zoneFill[index - 1];
        std::array<float, 4> color{};
        for (size_t channel = 0; channel < color.size(); ++channel) {
          color[channel] = static_cast<float>(fill[channel].current()) * opacity;
        }
        wlr_scene_rect_set_color(rect, color.data());
      }
    }
  }

  void SnapFlyout::setLit(std::optional<SnapZone> zone) {
    if (zone == m_lit) {
      return;
    }
    m_lit = zone;
    retargetZones(true);
    draw();
    scheduleFrame();
  }

  bool SnapFlyout::contains(double lx, double ly) const { return active() && holds(m_box, lx, ly); }

  bool SnapFlyout::reaches(double lx, double ly) const {
    const int bridge = scaledChrome(Tokens::componentSnapFlyoutBridge);
    return active() && holds({m_box.x, m_box.y - bridge, m_box.width, m_box.height + bridge}, lx, ly);
  }

  bool SnapFlyout::beside(double ly) const {
    return active() && ly < m_box.y + m_box.height + scaledChrome(Tokens::componentSnapFlyoutBridge);
  }

  std::optional<SnapZone> SnapFlyout::zoneAt(double lx, double ly) const {
    if (!contains(lx, ly)) {
      return std::nullopt;
    }
    for (const Mini& mini : m_minis) {
      for (const auto& [zone, box] : mini.zones) {
        if (holds(box, lx, ly)) {
          return zone;
        }
      }
    }
    return std::nullopt;
  }

  std::optional<SnapZone> SnapFlyout::hover(double lx, double ly) {
    if (!active()) {
      return std::nullopt;
    }
    const std::optional<SnapZone> zone = zoneAt(lx, ly);
    setLit(zone);
    return zone;
  }

  void SnapFlyout::snap(SnapZone zone) {
    View* view = m_view.get();
    close();
    if (view != nullptr
        && view->snapTo(SnapSpot{zone})
        && view->snapSpot() == std::optional<SnapSpot>(zone)
        && m_onSnapped) {
      m_onSnapped(*view, zone);
    }
  }

  bool SnapFlyout::press(double lx, double ly) {
    if (!active()) {
      return false;
    }
    if (const std::optional<SnapZone> zone = zoneAt(lx, ly)) {
      snap(*zone);
      return true;
    }
    if (contains(lx, ly)) {
      return true;
    }
    close();
    return false;
  }

  bool SnapFlyout::key(uint32_t keysym) {
    if (!active()) {
      return false;
    }
    // Every zone in reading order: Left/Right step through them, Up/Down jump a row of layouts.
    std::vector<SnapZone> order;
    for (const Mini& mini : m_minis) {
      for (const auto& [zone, box] : mini.zones) {
        order.push_back(zone);
      }
    }
    const auto at = std::ranges::find(order, m_lit.value_or(SnapZone{}));
    const auto index = static_cast<long>(at == order.end() ? 0 : at - order.begin());
    const auto count = static_cast<long>(order.size());
    const auto step = [&](long by) { setLit(order[static_cast<size_t>(((index + by) % count + count) % count)]); };
    const auto row = [&](int by) {
      const SnapZone current = m_lit.value_or(SnapZone{});
      const int layout = (static_cast<int>(current.layout) + by * kColumns + static_cast<int>(kSnapLayouts))
          % static_cast<int>(kSnapLayouts);
      const auto zones = static_cast<uint8_t>(snapLayoutZones(static_cast<size_t>(layout)));
      setLit(SnapZone{.layout = static_cast<uint8_t>(layout), .zone = std::min<uint8_t>(current.zone, zones - 1)});
    };
    switch (keysym) {
    case XKB_KEY_Left:
      step(-1);
      return true;
    case XKB_KEY_Right:
    case XKB_KEY_Tab:
      step(1);
      return true;
    case XKB_KEY_Up:
      row(-1);
      return true;
    case XKB_KEY_Down:
      row(1);
      return true;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
    case XKB_KEY_space:
      if (m_lit.has_value()) {
        snap(*m_lit);
      }
      return true;
    case XKB_KEY_Escape:
      close();
      return true;
    default:
      close();
      return false;
    }
  }
} // namespace andromeda
