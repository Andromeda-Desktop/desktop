#include "view/agent_mark.h"

#include "core/color.h"
#include "design_tokens.h"
#include "settings/appearance_settings.h"
#include "scene/border_rect.h"
#include "scene/text_buffer.h"
#include "scene/border_ring.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cairo.h>
#include <cmath>

namespace andromeda {

  namespace {
    constexpr int kWorksWidth = 2;
    constexpr int kQuietWidth = 1;
    constexpr float kQuietAlpha = 0.45F;
    constexpr int kArrowSize = 20;
    constexpr int kPillOffset = 16;
    constexpr int kPillHeight = 20;
    constexpr int kPillPadding = 8;
    constexpr int kNameWidth = 160;

    std::array<float, 4> accentColor() {
      const AppearanceSettings& appearance = appearanceSettings();
      const Tokens::Scheme& scheme = appearance.scheme == ColorScheme::Light ? Tokens::schemeLight : Tokens::schemeDark;
      return appearance.accent.value_or(tokenColor(scheme.accent));
    }

    wlr_buffer* arrowBuffer(const std::array<float, 4>& color, double scale) {
      const int pixels = rasterPixels(kArrowSize, scale);
      cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pixels, pixels);
      cairo_t* cairo = cairo_create(surface);
      cairo_scale(cairo, pixels / 14.0, pixels / 14.0);
      cairo_move_to(cairo, 2, 1);
      cairo_line_to(cairo, 11.5, 6);
      cairo_line_to(cairo, 7.3, 7.2);
      cairo_line_to(cairo, 5.5, 11.5);
      cairo_close_path(cairo);
      cairo_set_line_join(cairo, CAIRO_LINE_JOIN_ROUND);
      cairo_set_source_rgba(cairo, 1, 1, 1, 1);
      cairo_set_line_width(cairo, 2);
      cairo_stroke_preserve(cairo);
      cairo_set_source_rgba(cairo, color[0], color[1], color[2], 1);
      cairo_fill(cairo);
      cairo_destroy(cairo);
      wlr_buffer* buffer = imageBuffer(surface);
      cairo_surface_destroy(surface);
      return buffer;
    }
  } // namespace

  AgentMark::AgentMark(wlr_scene_tree* parent) : m_parent(parent) {
    const float none[4] = {0.0F, 0.0F, 0.0F, 0.0F};
    m_edge = wlr_scene_border_create(m_parent, none, none);
    wlr_scene_node_set_capture_excluded(&m_edge->node, true);
  }

  AgentMark::~AgentMark() {
    dropPointer();
    wlr_scene_node_destroy(&m_edge->node);
  }

  void AgentMark::setLook(const Look& look) {
    if (m_look == look) {
      return;
    }
    if (m_look.name != look.name) {
      dropPointer();
    }
    m_look = look;
    if (!look.works) {
      m_place.reset();
    }
    drawEdge();
    placePointer();
  }

  void AgentMark::layout(const ViewChromeGeometry& geometry, bool inside) {
    if (m_geometry == geometry && m_inside == inside) {
      return;
    }
    if (m_geometry.scale != geometry.scale) {
      dropPointer();
    }
    m_geometry = geometry;
    m_inside = inside;
    drawEdge();
    placePointer();
  }

  void AgentMark::setAlpha(float alpha) {
    if (m_alpha == alpha) {
      return;
    }
    m_alpha = alpha;
    drawEdge();
    fadePointer();
  }

  void AgentMark::pointAt(const std::string& agent, double x, double y) {
    if (m_look.works && m_look.agent != agent) {
      return;
    }
    m_place = Place{.agent = agent, .x = x, .y = y};
    placePointer();
    raisePointer();
  }

  void AgentMark::pointBy(double dx, double dy) {
    if (m_place) {
      m_place->x += dx;
      m_place->y += dy;
      placePointer();
    }
  }

  void AgentMark::raisePointer() {
    if (m_pointer != nullptr) {
      wlr_scene_node_raise_to_top(&m_pointer->node);
    }
  }

  void AgentMark::reload() {
    dropPointer();
    drawEdge();
    placePointer();
  }

  void AgentMark::drawEdge() {
    const int width = m_look.works ? kWorksWidth : kQuietWidth;
    const int inset = m_inside ? width : -m_geometry.borderInset;
    const int contentWidth = m_geometry.contentWidth - 2 * inset;
    const int contentHeight = m_geometry.contentHeight + m_geometry.titleBarHeight - 2 * inset;
    const bool shown = contentWidth > 0 && contentHeight > 0;
    wlr_scene_node_set_enabled(&m_edge->node, shown);
    if (!shown) {
      return;
    }
    float color[4];
    premultiplied(color, accentColor(), m_alpha * (m_look.works ? 1.0F : kQuietAlpha));
    wlr_scene_border_set_colors(m_edge, color, color);
    // Around the window its corner grows by the edge.
    const int radius = m_inside || m_geometry.cornerRadius <= 0 ? 0 : m_geometry.cornerRadius + width;
    BorderRing ring = makeBorderRing(contentWidth, contentHeight, radius, width, 0);
    ring.box.x += inset;
    ring.box.y += inset - m_geometry.titleBarHeight;
    applyBorderGeometry(m_edge, ring, width, 0);
  }

  void AgentMark::dropPointer() {
    if (m_pointer != nullptr) {
      wlr_scene_node_destroy(&m_pointer->node);
    }
    m_pointer = nullptr;
    m_arrow = nullptr;
    m_pill = nullptr;
    m_label = nullptr;
  }

  void AgentMark::drawPointer() {
    m_pointer = wlr_scene_tree_create(m_parent);
    wlr_scene_node_set_capture_excluded(&m_pointer->node, true);
    const std::array<float, 4> accent = accentColor();
    if (wlr_buffer* arrow = arrowBuffer(accent, m_geometry.scale)) {
      m_arrow = addTextNode(m_pointer, {.buffer = arrow, .logicalWidth = kArrowSize, .logicalHeight = kArrowSize});
    }
    const std::string markup = "<span foreground=\"#ffffff\" weight=\"600\">" + escapeMarkup(m_look.name) + "</span>";
    const std::string font = tokenFont(Tokens::typeCaption);
    const TextBufferResult text = renderTextBuffer(
        {.markup = markup,
         .font = font,
         .maxWidth = kNameWidth,
         .padding = 0,
         .scale = m_geometry.scale,
         .ellipsize = true}
    );
    if (text.buffer == nullptr) {
      fadePointer();
      return;
    }
    m_pill = wlr_scene_rect_create(m_pointer, text.logicalWidth + 2 * kPillPadding, kPillHeight, accent.data());
    m_pill->accepts_input = false;
    wlr_scene_rect_set_corner_radius(m_pill, kPillHeight / 2);
    wlr_scene_node_set_position(&m_pill->node, kPillOffset, kPillOffset);
    m_label = addTextNode(m_pointer, text);
    wlr_scene_node_set_position(
        &m_label->node, kPillOffset + kPillPadding, kPillOffset + (kPillHeight - text.logicalHeight) / 2
    );
    fadePointer();
  }

  void AgentMark::fadePointer() {
    const float opacity = std::clamp(m_alpha, 0.0F, 1.0F);
    for (wlr_scene_buffer* buffer : {m_arrow, m_label}) {
      if (buffer != nullptr) {
        wlr_scene_buffer_set_opacity(buffer, opacity);
      }
    }
    if (m_pill != nullptr) {
      float color[4];
      premultiplied(color, accentColor(), opacity);
      wlr_scene_rect_set_color(m_pill, color);
    }
  }

  void AgentMark::placePointer() {
    const bool shown = m_look.works && m_place && m_place->agent == m_look.agent;
    if (!shown) {
      dropPointer();
      return;
    }
    if (m_pointer == nullptr) {
      drawPointer();
    }
    // The arrow's tip is 2 by 1 of 14 inside its picture.
    wlr_scene_node_set_position(
        &m_pointer->node, static_cast<int>(std::lround(m_place->x - kArrowSize * 2.0 / 14.0)),
        static_cast<int>(std::lround(m_place->y - kArrowSize / 14.0))
    );
  }

} // namespace andromeda
