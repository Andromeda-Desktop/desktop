#include "scene/glass_mask.h"

#include "server/surface_motion.h"
#include "wlr.h"

#include <algorithm>
#include <utility>

namespace andromeda {

  namespace {
    // A coverage mask reads as a distance map that holds half a px each way: its own antialiasing is the outline.
    constexpr float kCoverageSpread = 0.5F;
    constexpr int kBackdropRecheckMs = 16;
  } // namespace

  int GlassMask::pollBackdrop(const DskSurfaceManager* dsk, wlr_surface* surface) {
    fx_backdrop_luminance sample{};
    if (m_blur.pollBackdrop(&sample)) {
      const glass::Ink next = glass::nextClockGlass(m_glass, sample.mean);
      const double tone = next == glass::Ink::Black ? 1.0 : 0.0;
      const bool first = !std::exchange(m_measured, true);
      if (dsk != nullptr && surface != nullptr && next != m_glass) {
        dsk->sendGlassMaskInk(surface, next == glass::Ink::Black ? glass::Ink::White : glass::Ink::Black, !first);
      }
      if (first) {
        m_tone.snap(tone);
        applyLook();
      } else if (next != m_glass) {
        m_tone.steerSpring(tone, SurfaceMotion::springConfig(SurfaceMotion::Curve::SpringAdapt));
      }
      m_glass = next;
    }
    return m_blur.backdropPending() ? kBackdropRecheckMs : 0;
  }

  bool GlassMask::tick(double nowMsec) {
    const bool toned = m_tone.tick(nowMsec);
    if (toned) {
      applyLook();
    }
    const bool fronted = m_frontStrength.tick(nowMsec);
    if (fronted) {
      applyFront();
    }
    return toned || fronted;
  }

  void GlassMask::applyFront() {
    m_blur.setFront(m_front, static_cast<float>(std::clamp(m_frontStrength.current(), 0.0, 1.0)));
  }

  void GlassMask::updateFront(wlr_scene_tree* tree, const DskSurfaceManager::State& state, bool maskShown) {
    if (state.glassMaskFront == nullptr) {
      dropFront();
      return;
    }
    if (m_front != nullptr && m_frontSerial == state.glassMaskFrontSerial) {
      return;
    }
    const bool added = m_front == nullptr;
    wlr_scene_buffer* front = wlr_scene_buffer_create(tree, state.glassMaskFront);
    if (front == nullptr) {
      dropFront();
      return;
    }
    wlr_scene_node_set_enabled(&front->node, false);
    if (!added) {
      wlr_scene_node_destroy(&m_front->node);
    } else if (maskShown) {
      m_frontStrength.snap(0.0);
      m_frontStrength.steerSpring(1.0, SurfaceMotion::springConfig(SurfaceMotion::Curve::SpringAdapt));
    } else {
      m_frontStrength.snap(1.0);
    }
    m_front = front;
    m_frontSerial = state.glassMaskFrontSerial;
  }

  void GlassMask::dropFront() {
    m_frontStrength.snap(1.0);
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
    m_look.recipe = glass::recipe(glass::Role::Clock, configRoleSettings());
    if (shape.spread > 0.0F) {
      m_blur.setMaskShape(shape.spread, shape.thickness);
    } else {
      m_look.recipe.bezel = m_look.recipe.bend = m_look.recipe.rim = 0.0F;
      m_blur.setMaskShape(kCoverageSpread, static_cast<float>(std::min(box.width, box.height)));
    }
    applyLook();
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
