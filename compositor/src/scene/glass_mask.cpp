#include "scene/glass_mask.h"

#include "settings/animation_settings.h"
#include "settings/appearance_settings.h"
#include "surface/surface_motion.h"
#include "wlr.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace andromeda {

  namespace {
    // A coverage mask reads as a distance map that holds half a px each way: its own antialiasing is the outline.
    constexpr float kCoverageSpread = 0.5F;
    // How long the picture behind a clock must ask for the other glass. A clock is read at a glance and stays put, so it
    // waits longer than a surface that opens.
    constexpr int kGlassHoldMs = 600;
    // Reduced motion switches the front at once, as it does the client's blur behind the clock.
    bool frontFades() { return animationSettings().enabled && !appearanceSettings().reduceMotion; }
  } // namespace

  std::array<float, FX_BACKDROP_SAMPLES> GlassMask::leftBy(wlr_buffer* front) {
    std::array<float, FX_BACKDROP_SAMPLES> leaves = allShown();
    void* data = nullptr;
    uint32_t format = 0;
    size_t stride = 0;
    if (!wlr_buffer_begin_data_ptr_access(front, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride)) {
      return leaves;
    }
    // ARGB8888, as set_glass_mask_front takes it.
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (int i = 0; i < FX_BACKDROP_SAMPLES; ++i) {
      const int x = ((2 * (i % FX_BACKDROP_COLUMNS)) + 1) * front->width / (2 * FX_BACKDROP_COLUMNS);
      const int y = ((2 * (i / FX_BACKDROP_COLUMNS)) + 1) * front->height / (2 * FX_BACKDROP_ROWS);
      const uint8_t alpha = bytes[(static_cast<size_t>(y) * stride) + (static_cast<size_t>(x) * 4) + 3];
      leaves[static_cast<size_t>(i)] = 1.0F - (static_cast<float>(alpha) / 255.0F);
    }
    wlr_buffer_end_data_ptr_access(front);
    return leaves;
  }

  std::optional<float> GlassMask::shownBackdrop(const fx_backdrop_luminance& sample) const {
    constexpr float kDisplayGamma = 2.2F;
    constexpr float kLeast = 0.5F;
    float light = 0.0F;
    float seen = 0.0F;
    for (size_t i = 0; i < m_frontLeaves.size(); ++i) {
      light += m_frontLeaves[i] * std::pow(sample.grid[i], kDisplayGamma);
      seen += m_frontLeaves[i];
    }
    return seen < kLeast ? std::nullopt : std::optional(std::pow(light / seen, 1.0F / kDisplayGamma));
  }

  int GlassMask::pollBackdrop(const DskSurfaceManager* dsk, wlr_surface* surface) {
    fx_backdrop_luminance sample{};
    if (m_blur.pollBackdrop(&sample)) {
      const std::optional<float> shown = shownBackdrop(sample);
      m_backdrop = shown ? shown : m_backdrop.value_or(sample.mean);
    }
    int dueMs = m_blur.backdropPollMs();
    if (!m_backdrop) {
      return dueMs;
    }
    // A clock that is dragged keeps its glass until it lies still.
    std::pair<int, int> place = m_place;
    if (m_mask != nullptr) {
      wlr_scene_node_coords(&m_mask->node, &place.first, &place.second);
    }
    const bool moving = std::exchange(m_place, place) != place;
    const bool first = !m_glass.decided();
    const glass::Ink was = first ? glass::Ink::Black : m_glass.ink();
    const glass::Ink wanted = glass::nextClockGlass(was, *m_backdrop, m_look.recipe);
    if (!m_glass.ask(wanted, moving, std::chrono::steady_clock::now(), dueMs, kGlassHoldMs)) {
      return dueMs;
    }
    const glass::Ink next = m_glass.ink();
    const double tone = next == glass::Ink::Black ? 1.0 : 0.0;
    if (dsk != nullptr && surface != nullptr && next != was) {
      dsk->sendGlassMaskInk(surface, next == glass::Ink::Black ? glass::Ink::White : glass::Ink::Black, !first);
    }
    if (first) {
      m_tone.snap(tone);
      applyLook();
    } else {
      m_tone.steerSpring(tone, SurfaceMotion::springConfig(SurfaceMotion::Curve::SpringAdapt));
    }
    return dueMs;
  }

  bool GlassMask::tick(double nowMsec) {
    const bool toned = m_tone.tick(nowMsec);
    if (toned) {
      applyLook();
    }
    const bool fronted = m_frontStrength.tick(nowMsec);
    if (fronted) {
      if (m_frontLeaving && !m_frontStrength.animating()) {
        dropFront();
      } else {
        applyFront();
      }
    }
    return toned || fronted;
  }

  void GlassMask::applyFront() {
    m_blur.setFront(m_front, static_cast<float>(std::clamp(m_frontStrength.current(), 0.0, 1.0)));
  }

  void GlassMask::updateFront(wlr_scene_tree* tree, const DskSurfaceManager::State& state, bool maskShown) {
    if (state.glassMaskFront == nullptr) {
      leaveFront(maskShown);
      return;
    }
    if (m_front != nullptr && !m_frontLeaving && m_frontSerial == state.glassMaskFrontSerial) {
      return;
    }
    const bool added = m_front == nullptr;
    const bool fades = added && maskShown && frontFades();
    wlr_scene_buffer* front = wlr_scene_buffer_create(tree, state.glassMaskFront);
    if (front == nullptr) {
      dropFront();
      return;
    }
    wlr_scene_node_set_enabled(&front->node, false);
    if (!added) {
      wlr_scene_node_destroy(&m_front->node);
    } else {
      m_frontStrength.snap(fades ? 0.0 : 1.0);
    }
    // A new front, or one that returns while the last one leaves, goes on to full from where it is.
    if (fades || m_frontLeaving) {
      m_frontStrength.steerSpring(1.0, SurfaceMotion::springConfig(SurfaceMotion::Curve::SpringClose));
    }
    m_frontLeaving = false;
    m_front = front;
    m_frontLeaves = leftBy(state.glassMaskFront);
    m_frontSerial = state.glassMaskFrontSerial;
  }

  void GlassMask::leaveFront(bool maskShown) {
    if (m_front == nullptr || m_frontLeaving) {
      return;
    }
    if (!maskShown || !frontFades()) {
      dropFront();
      return;
    }
    // A front goes as something opens over the picture and comes back as it closes: the client's springs for that.
    m_frontStrength.steerSpring(0.0, SurfaceMotion::springConfig(SurfaceMotion::Curve::SpringOpen));
    m_frontLeaving = true;
    m_frontLeaves = allShown();
  }

  void GlassMask::dropFront() {
    m_frontLeaving = false;
    m_frontStrength.snap(1.0);
    m_frontLeaves = allShown();
    if (m_front != nullptr) {
      // Unset on the blur before the node goes: only that damages it.
      m_blur.setFront(nullptr, 1.0F);
      wlr_scene_node_destroy(&m_front->node);
      m_front = nullptr;
    }
  }

  void GlassMask::applyLook() {
    m_look.ink = static_cast<float>(std::clamp(m_tone.current(), 0.0, 1.0));
    m_blur.setGlass(m_look);
  }

  void GlassMask::hide() {
    if (m_mask != nullptr) {
      wlr_scene_node_destroy(&m_mask->node);
      m_mask = nullptr;
    }
    m_serial = 0;
    dropFront();
    m_blur.hide();
  }

  void GlassMask::copyInto(wlr_scene_tree* tree) const {
    if (m_mask == nullptr || m_mask->buffer == nullptr || !m_blur.active()) {
      return;
    }
    wlr_scene_buffer* mask = wlr_scene_buffer_create(tree, m_mask->buffer);
    if (mask == nullptr) {
      return;
    }
    wlr_scene_node_set_enabled(&mask->node, false);
    if (m_mask->dst_width > 0 && m_mask->dst_height > 0) {
      wlr_scene_buffer_set_dest_size(mask, m_mask->dst_width, m_mask->dst_height);
    }
    wlr_scene_node_set_position(&mask->node, m_mask->node.x, m_mask->node.y);
    if (wlr_scene_blur* glass = m_blur.copyInto(tree); glass != nullptr) {
      const auto* shown = wlr_scene_blur_from_node(m_blur.sceneNode());
      wlr_scene_blur_set_transparency_mask_source(glass, mask);
      wlr_scene_blur_set_shape(glass, shown->shape_spread, shown->shape_thickness);
      wlr_scene_node_raise_to_top(&glass->node);
      // What stands in front of the clock stays in front of the copy.
      if (wlr_scene_buffer* front = m_front != nullptr ? wlr_scene_buffer_create(tree, m_front->buffer) : nullptr) {
        wlr_scene_node_set_enabled(&front->node, false);
        wlr_scene_blur_set_front(glass, front, shown->front_strength);
      }
    }
  }

  void GlassMask::update(wlr_scene_tree* tree, wlr_surface* surface, const DskSurfaceManager::State* state) {
    if (tree == nullptr || state == nullptr || state->glassMask == nullptr || wlr_box_empty(&state->glassMaskBox)) {
      hide();
      return;
    }
    const bool maskShown = m_mask != nullptr;
    if (m_mask == nullptr || m_serial != state->glassMaskSerial) {
      // A new node per mask: changing the blur's mask source damages it, a new buffer on a hidden node would not.
      if (m_mask != nullptr) {
        wlr_scene_node_destroy(&m_mask->node);
      }
      m_mask = wlr_scene_buffer_create(tree, state->glassMask);
      if (m_mask == nullptr) {
        m_blur.hide();
        return;
      }
      wlr_scene_node_set_enabled(&m_mask->node, false);
      m_serial = state->glassMaskSerial;
    }
    const wlr_box& box = state->glassMaskBox;
    const DskSurfaceManager::GlassMaskShape& shape = state->glassMaskShape;
    glass::RoleSettings settings = configRoleSettings();
    settings.tint = std::lerp(settings.tint, 1.0F, state->glassMaskFrost);
    m_look.recipe = glass::recipe(glass::Role::Clock, settings);
    if (shape.spread > 0.0F) {
      m_blur.setMaskShape(shape.spread, shape.thickness);
    } else {
      m_look.recipe.bezel = m_look.recipe.bend = m_look.recipe.rim = 0.0F;
      m_blur.setMaskShape(kCoverageSpread, static_cast<float>(std::min(box.width, box.height)));
    }
    applyLook();
    m_opacity = state->glassMaskOpacity;
    applyAlpha();
    m_blur.setLive(true);
    m_blur.setBackdropSampling(true);
    m_blur.update(
        tree, surface, box, box, corner_radii_none(), nullptr,
        SurfaceBlurOptions{.ignoreAlpha = 0.0F, .enabled = true, .optimized = false, .always = true}, 1.0F, m_mask
    );
    m_blur.raiseToTop();
    updateFront(tree, *state, maskShown);
    applyFront();
  }

} // namespace andromeda
