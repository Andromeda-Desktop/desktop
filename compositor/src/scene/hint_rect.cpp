#include "scene/hint_rect.h"

#include "config/config.h"
#include "output/output.h"
#include "scene/border_rect.h"
#include "scene/color.h"
#include "scene/glass_panel.h"
#include "server/server.h"

// clang-format off
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include "wlr.h"
// clang-format on

namespace andromeda {

  namespace {
    constexpr int kRingWidth = 3;
    constexpr float kRingFill = 0.18F;
    constexpr int kGlowSigma = 8;
    constexpr float kGlowAlpha = 0.7F;
    // Steps of the Edge gradient: 3 px each on a 72 px band, about 4 8-bit levels apart at 35 % accent.
    constexpr int kEdgeBands = 24;
    constexpr float kEdgeAlpha = 0.35F;

    bool sameBox(const wlr_box& left, const wlr_box& right) {
      return left.x == right.x && left.y == right.y && left.width == right.width && left.height == right.height;
    }

    // Reduced motion puts the hint at its target at once (rulebook 7.8).
    bool moves() { return config().animation.enabled && !config().appearance.reduceMotion; }
  } // namespace

  HintRect::HintRect(Server& server, wlr_scene_tree* parent, HintOrder order)
      : m_server(&server), m_parent(parent), m_order(order) {
    m_server->registerAnimatable(this);
  }

  HintRect::~HintRect() {
    m_server->unregisterAnimatable(this);
    hideImmediate();
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
      m_tree = nullptr;
      m_rect = nullptr;
      m_ring = nullptr;
      m_glow = nullptr;
      m_pane.reset();
      m_bands.clear();
    }
  }

  void HintRect::ensureScene() {
    if (m_tree != nullptr) {
      return;
    }
    m_tree = wlr_scene_tree_create(m_parent);
    float color[4]{};
    m_rect = wlr_scene_rect_create(m_tree, 1, 1, color);
    m_rect->accepts_input = false;
    wlr_scene_node_set_enabled(&m_tree->node, false);
  }

  void HintRect::show(
      Output* output, const wlr_box& box, int cornerRadius, HintLook look, wlr_edges strong, std::optional<Point> growsFrom
  ) {
    if (box.width <= 0 || box.height <= 0) {
      hideImmediate();
      return;
    }

    // A gradient has no way from one edge to another: a new edge fades in afresh.
    if (look == HintLook::Edge && strong != m_strong) {
      hideImmediate();
    }
    ensureScene();
    if (cornerRadius != m_radius) {
      m_radius = cornerRadius;
      m_ringWidth = 0; // rebuild the ring for the new radius
    }
    wlr_scene_rect_set_corner_radius(m_rect, cornerRadius);
    const bool newLook = look != m_look;
    if (newLook) {
      m_look = look;
      m_ringWidth = 0;
      if (look == HintLook::Ring && m_ring == nullptr) {
        const float clear[4]{};
        // In its own tree, inset by its width, so the ring sits inside the box like the prototype's inset shadow.
        wlr_scene_tree* ringTree = wlr_scene_tree_create(m_tree);
        if (ringTree != nullptr) {
          m_ring = wlr_scene_border_create(ringTree, clear, clear);
        }
      }
      if (look == HintLook::Glow && m_glow == nullptr) {
        const float clear[4]{};
        m_glow = wlr_scene_shadow_create(m_tree, 1, 1, 0, static_cast<float>(kGlowSigma), clear);
        if (m_glow != nullptr) {
          wlr_scene_node_lower_to_bottom(&m_glow->node);
        }
      }
      if (m_ring != nullptr) {
        wlr_scene_node_set_enabled(&m_ring->node.parent->node, look == HintLook::Ring);
      }
      if (look == HintLook::Pane && m_pane == nullptr) {
        m_pane = std::make_unique<GlassPanel>(m_tree, glass::Role::Menu);
      }
      if (m_pane != nullptr) {
        m_pane->setEnabled(look == HintLook::Pane);
      }
      wlr_scene_node_set_enabled(&m_rect->node, look != HintLook::Pane);
      if (m_glow != nullptr) {
        wlr_scene_node_set_enabled(&m_glow->node, look == HintLook::Glow);
      }
      if (look == HintLook::Edge && m_bands.empty()) {
        const float clear[4]{};
        for (int i = 0; i < kEdgeBands; ++i) {
          wlr_scene_rect* band = wlr_scene_rect_create(m_tree, 1, 1, clear);
          band->accepts_input = false;
          m_bands.push_back(band);
        }
      }
      for (wlr_scene_rect* band : m_bands) {
        wlr_scene_node_set_enabled(&band->node, look == HintLook::Edge);
      }
    }
    m_strong = strong;

    // Taken over while it fades out: the fade turns round from the alpha and speed on screen.
    if (!m_visible) {
      wlr_scene_node_set_enabled(&m_tree->node, true);
      if (config().animation.enabled) {
        m_alpha.steerSpring(1.0, motionSpring(Tokens::springFade));
      } else {
        m_alpha.snap(1.0);
      }
      m_visible = true;
    }
    if (look == HintLook::Pane && (output != m_output || newLook)) {
      m_pane->open(output, box, [this] {
        applyState();
        if (m_output != nullptr) {
          m_output->requestFrame();
        }
      });
    }
    if (output != m_output) {
      const double k = growsFrom && moves() ? Tokens::motionFaceScale : 1.0;
      const auto [x, y] = growsFrom.value_or(Point{});
      m_x.snap(x + (box.x - x) * k);
      m_y.snap(y + (box.y - y) * k);
      m_w.snap(box.width * k);
      m_h.snap(box.height * k);
      if (k != 1.0) {
        retargetGeometry(box, Tokens::springOpen);
      }
      m_targetBox = box;
    } else if (!sameBox(box, m_targetBox)) {
      retargetGeometry(box, Tokens::springSnap);
      m_targetBox = box;
    }

    m_output = output;
    applyState();
    if (m_order == HintOrder::Top) {
      wlr_scene_node_raise_to_top(&m_tree->node);
    } else {
      wlr_scene_node_lower_to_bottom(&m_tree->node);
    }
    output->requestFrame();
  }

  void HintRect::hide() {
    if (!m_visible) {
      return;
    }
    if (!config().animation.enabled || m_output == nullptr) {
      hideImmediate();
      return;
    }
    m_visible = false;
    m_alpha.steerSpring(0.0, motionSpring(Tokens::springFadeOut));
    m_output->requestFrame();
  }

  void HintRect::hideImmediate() {
    // A hidden hint animates on no output, so nothing may keep running.
    m_alpha.snap(0.0);
    for (AnimatedValue* axis : {&m_x, &m_y, &m_w, &m_h}) {
      axis->snap(axis->target());
    }
    if (m_tree != nullptr) {
      wlr_scene_node_set_enabled(&m_tree->node, false);
    }
    m_visible = false;
    m_output = nullptr;
  }

  bool HintRect::tickAnimations(double nowMsec) {
    // Rulebook 7.1 rule 9: a spring stops once it can no longer move a pixel or an 8-bit opacity level.
    const auto tickTail = [nowMsec](AnimatedValue& value, double pixelsPerUnit) {
      const bool ticked = value.tick(nowMsec);
      if (ticked && value.animating()) {
        static_cast<void>(value.finishSpringTail(pixelsPerUnit));
      }
      return ticked;
    };
    const bool alphaTicked = tickTail(m_alpha, 255.0);
    const bool xTicked = tickTail(m_x, 1.0);
    const bool yTicked = tickTail(m_y, 1.0);
    const bool widthTicked = tickTail(m_w, 1.0);
    const bool heightTicked = tickTail(m_h, 1.0);
    const bool geometryTicked = xTicked || yTicked || widthTicked || heightTicked;
    if (!m_visible && m_output != nullptr && !m_alpha.animating()) {
      hideImmediate();
    } else if (alphaTicked || geometryTicked) {
      applyState();
    }
    return hasActiveAnimations();
  }

  bool HintRect::hasActiveAnimations() const {
    return m_alpha.animating() || m_x.animating() || m_y.animating() || m_w.animating() || m_h.animating();
  }

  void HintRect::retargetGeometry(const wlr_box& box, const Tokens::Spring& token) {
    const SpringConfig spring = motionSpring(token);
    const std::array<std::pair<AnimatedValue*, int>, 4> axes{
        {{&m_x, box.x}, {&m_y, box.y}, {&m_w, box.width}, {&m_h, box.height}}
    };
    for (const auto& [value, to] : axes) {
      if (moves()) {
        value->steerSpring(to, spring);
      } else {
        value->snap(to);
      }
    }
  }

  void HintRect::applyState() {
    const int x = static_cast<int>(std::lround(m_x.current()));
    const int y = static_cast<int>(std::lround(m_y.current()));
    const int width = static_cast<int>(std::max(1L, std::lround(m_w.current())));
    const int height = static_cast<int>(std::max(1L, std::lround(m_h.current())));
    const auto alpha = static_cast<float>(std::clamp(m_alpha.current(), 0.0, 1.0));
    if (m_look == HintLook::Pane) {
      // The panel takes its box in layout coordinates.
      wlr_scene_node_set_position(&m_tree->node, 0, 0);
      m_pane->place(wlr_box{x, y, width, height}, m_radius, alpha);
      return;
    }
    wlr_scene_node_set_position(&m_tree->node, x, y);
    wlr_scene_rect_set_size(m_rect, width, height);
    const std::array<float, 4> hint = insertHintColor(config().colors);
    // Ring and Glow draw the hint colour at full strength, so a user's own hint colour carries into them.
    std::array<float, 4> solid = hint;
    solid[3] = 1.0F;
    float color[4]{};
    switch (m_look) {
    case HintLook::Fill:
      premultiplied(color, hint, alpha);
      break;
    case HintLook::Ring:
      premultiplied(color, solid, alpha * kRingFill);
      break;
    case HintLook::Glow:
      premultiplied(color, solid, alpha);
      break;
    case HintLook::Pane:
    case HintLook::Edge:
      break;
    }
    wlr_scene_rect_set_color(m_rect, color);

    if (m_look == HintLook::Ring && m_ring != nullptr) {
      // The ring's geometry is rebuilt only while the box changes size, not on every fade step.
      if (width != m_ringWidth || height != m_ringHeight) {
        m_ringWidth = width;
        m_ringHeight = height;
        const int innerWidth = std::max(1, width - 2 * kRingWidth);
        const int innerHeight = std::max(1, height - 2 * kRingWidth);
        wlr_scene_node_set_position(&m_ring->node.parent->node, kRingWidth, kRingWidth);
        applyBorderGeometry(m_ring, makeBorderRing(innerWidth, innerHeight, m_radius, kRingWidth, 0), kRingWidth, 0);
      }
      float ring[4]{};
      premultiplied(ring, solid, alpha);
      wlr_scene_border_set_colors(m_ring, ring, ring);
    } else if (m_look == HintLook::Glow && m_glow != nullptr) {
      wlr_scene_node_set_position(&m_glow->node, -kGlowSigma, -kGlowSigma);
      if (m_glow->width != width + 2 * kGlowSigma || m_glow->height != height + 2 * kGlowSigma) {
        wlr_scene_shadow_set_size(m_glow, width + 2 * kGlowSigma, height + 2 * kGlowSigma);
      }
      if (m_glow->corner_radius != m_radius) {
        wlr_scene_shadow_set_corner_radius(m_glow, m_radius);
      }
      float glow[4]{};
      premultiplied(glow, solid, alpha * kGlowAlpha);
      wlr_scene_shadow_set_color(m_glow, glow);
    } else if (m_look == HintLook::Edge) {
      const bool vertical = (m_strong & (WLR_EDGE_TOP | WLR_EDGE_BOTTOM)) != 0;
      const bool fromEnd = (m_strong & (WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT)) != 0;
      const int depth = vertical ? height : width;
      for (int i = 0; i < kEdgeBands; ++i) {
        const int start = depth * i / kEdgeBands;
        const int size = std::max(1, depth * (i + 1) / kEdgeBands - start);
        const int offset = fromEnd ? depth - start - size : start;
        wlr_scene_rect* band = m_bands[static_cast<size_t>(i)];
        wlr_scene_node_set_position(&band->node, vertical ? 0 : offset, vertical ? offset : 0);
        wlr_scene_rect_set_size(band, vertical ? width : size, vertical ? size : height);
        float step[4]{};
        premultiplied(step, solid, alpha * kEdgeAlpha * (1.0F - (static_cast<float>(i) + 0.5F) / kEdgeBands));
        wlr_scene_rect_set_color(band, step);
      }
    }
  }

} // namespace andromeda
