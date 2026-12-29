#include "chrome/hover_ring.h"

#include "chrome/hover_click.h"
#include "core/animation_loop.h"
#include "core/color.h"
#include "core/event_time.h"
#include "design_tokens.h"
#include "output/output.h"
#include "output/screens.h"
#include "scene/scene_layers.h"
#include "scene/text_buffer.h"
#include "settings/appearance_settings.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cairo.h>
#include <cmath>
#include <numbers>

namespace andromeda {

  namespace {
    std::array<float, 4> accentColor() {
      const AppearanceSettings& appearance = appearanceSettings();
      const Tokens::Scheme& scheme = appearance.scheme == ColorScheme::Light ? Tokens::schemeLight : Tokens::schemeDark;
      return appearance.accent.value_or(tokenColor(scheme.accent));
    }

    void source(cairo_t* cairo, const std::array<float, 4>& color) {
      cairo_set_source_rgba(cairo, color[0], color[1], color[2], color[3]);
    }
  } // namespace

  HoverRing::HoverRing(AnimationLoop& loop, const SceneLayers& layers, const Screens& screens)
      : m_loop(loop), m_layers(layers), m_screens(screens) {
    m_loop.add(*this);
  }

  HoverRing::~HoverRing() {
    hide();
    m_loop.remove(*this);
  }

  void HoverRing::show(double x, double y, uint64_t since, uint64_t delay, bool steps) {
    m_since = since;
    m_delay = delay;
    m_steps = steps;
    if (m_node == nullptr) {
      // In the scene only while shown, so hit tests and frames cost nothing more without it.
      m_node = wlr_scene_buffer_create(&m_layers.scene()->tree, nullptr);
      if (m_node == nullptr) {
        return;
      }
      m_node->point_accepts_input = [](wlr_scene_buffer*, double*, double*) -> bool { return false; };
      m_pixels = 0;
    }
    // Above the lock, under the screen corners.
    wlr_scene_node_place_below(&m_node->node, &m_layers.screenCorners()->node);
    const Output* output = m_screens.at(x, y);
    if (output != nullptr) {
      m_output = output->wlr();
    }
    const float scale = output != nullptr ? output->wlr()->scale : 1.0F;
    const int size = scaledChrome(Tokens::componentHoverRingSize);
    const int pixels = std::max(1, static_cast<int>(std::ceil(size * static_cast<double>(scale))));
    wlr_scene_node_set_position(
        &m_node->node, static_cast<int>(std::lround(x - size / 2.0)), static_cast<int>(std::lround(y - size / 2.0))
    );
    const uint64_t now = monotonicNowMsec();
    const double fill = hoverRingFill(now > since ? now - since : 0, delay, steps);
    if (size != m_size || pixels != m_pixels) {
      m_size = size;
      m_pixels = pixels;
      draw(fill);
    } else if (steps && fill != m_fill) {
      draw(fill);
    }
  }

  void HoverRing::hide() {
    if (m_node != nullptr) {
      wlr_scene_node_destroy(&m_node->node);
      m_node = nullptr;
    }
  }

  bool HoverRing::tickAnimations(double nowMsec) {
    if (!hasActiveAnimations()) {
      return false;
    }
    const double elapsed = std::max(0.0, nowMsec - static_cast<double>(m_since));
    const double fill = hoverRingFill(static_cast<uint64_t>(elapsed), m_delay, false);
    if (fill != m_fill) {
      draw(fill);
    }
    return hasActiveAnimations();
  }

  bool HoverRing::hasActiveAnimations() const { return m_node != nullptr && !m_steps && m_fill < 1.0; }

  bool HoverRing::animatesOn(const Output* output) const { return output != nullptr && output->wlr() == m_output; }

  void HoverRing::draw(double fill) {
    m_fill = fill;
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, m_pixels, m_pixels);
    cairo_t* cairo = cairo_create(surface);
    cairo_scale(
        cairo, m_pixels / static_cast<double>(Tokens::componentHoverRingSize),
        m_pixels / static_cast<double>(Tokens::componentHoverRingSize)
    );
    const double centre = Tokens::componentHoverRingSize / 2.0;
    cairo_set_line_width(cairo, Tokens::componentHoverRingStroke);
    cairo_arc(cairo, centre, centre, Tokens::componentHoverRingRadius, 0.0, 2.0 * std::numbers::pi);
    source(cairo, tokenColor(Tokens::componentHoverRingTrack));
    cairo_stroke(cairo);
    if (fill > 0.0) {
      // From the top, clockwise.
      const double from = -std::numbers::pi / 2.0;
      cairo_set_line_cap(cairo, CAIRO_LINE_CAP_ROUND);
      cairo_arc(cairo, centre, centre, Tokens::componentHoverRingRadius, from, from + fill * 2.0 * std::numbers::pi);
      source(cairo, accentColor());
      cairo_stroke(cairo);
    }
    cairo_destroy(cairo);
    wlr_buffer* buffer = imageBuffer(surface);
    cairo_surface_destroy(surface);
    if (buffer == nullptr) {
      return;
    }
    wlr_scene_buffer_set_buffer(m_node, buffer);
    wlr_scene_buffer_set_dest_size(m_node, m_size, m_size);
    wlr_buffer_drop(buffer);
  }

} // namespace andromeda
