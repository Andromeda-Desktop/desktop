#include "output/zoom.h"

#include "core/animation.h"
#include "core/animation_loop.h"
#include "core/color.h"
#include "core/log.h"
#include "core/render_device.h"
#include "design_tokens.h"
#include "model/magnifier_port.h"
#include "model/model_context.h"
#include "output/output_frame.h"
#include "scene/surface_shadow.h"
#include "settings/animation_settings.h"
#include "settings/appearance_settings.h"

extern "C" {
#include <wlr/util/transform.h>
}

#include <algorithm>
#include <andromedafx/render/color_profile.h>
#include <andromedafx/render/magnified_window.h>
#include <cmath>

namespace andromeda {

  namespace {
    constexpr Logger kLog("zoom");

    wlr_render_color premultipliedColor(const std::array<float, 4>& color) {
      std::array<float, 4> out{};
      premultiplied(out.data(), color, 1.0F);
      return {.r = out[0], .g = out[1], .b = out[2], .a = out[3]};
    }
  } // namespace

  OutputZoom::OutputZoom(const ModelContext& model, Output& output, OutputFrame& frame)
      : m_model(model), m_output(output), m_frame(frame) {
    m_view.setMetrics({.margin = Tokens::componentZoomMargin, .lens = Tokens::componentZoomLens});
    m_model.animation.add(*this);
  }

  OutputZoom::~OutputZoom() {
    if (m_swapchain != nullptr) {
      wlr_swapchain_destroy(m_swapchain);
    }
    m_model.animation.remove(*this);
  }

  double OutputZoom::shown() const { return m_log.animating() ? std::max(1.0, std::exp(m_log.current())) : m_target; }

  void OutputZoom::updateScreen() {
    const wlr_box box = m_frame.layoutBox();
    m_view.setScreen(box.width, box.height);
  }

  template <typename Change> void OutputZoom::glide(const Change& change) {
    const double factor = shown();
    const ZoomPlacement before = m_view.place(factor);
    change();
    const ZoomPlacement after = m_view.place(factor);
    if (before == after) {
      return;
    }
    const std::array<double, 4> step{
        before.source.x - after.source.x, before.source.y - after.source.y, before.dest.x - after.dest.x,
        before.dest.y - after.dest.y
    };
    for (size_t i = 0; i < m_offset.size(); ++i) {
      if (!magnifies() || !mayMove()) {
        m_offset[i].snap(0);
        continue;
      }
      const double offset = m_offset[i].current() + step[i];
      m_offset[i].snap(offset);
      if (offset != 0) {
        m_offset[i].steerSpring(0, motionSpring(Tokens::springZoom));
      }
    }
    redraw();
  }

  void OutputZoom::set(double factor, ZoomStyle style, ZoomPointer pointer) {
    updateScreen();
    // A view on its way out keeps its style: a lens must not turn into a full-screen view while it leaves.
    if (factor <= 1.0 && magnifies()) {
      style = m_style;
    }
    const bool restyled = style != m_style;
    m_style = style;
    glide([&] {
      m_view.setMode(style, pointer);
      m_view.setFactor(factor);
    });
    if (restyled) {
      for (AnimatedValue& offset : m_offset) {
        offset.snap(0);
      }
    }
    if (factor == m_target) {
      if (restyled) {
        show();
      }
      return;
    }
    m_target = factor;
    const double target = std::log(factor);
    if (!mayMove()) {
      m_log.snap(target);
    } else {
      // Leaving the magnifier must not bounce against the whole screen.
      m_log.steerSpring(target, motionSpring(factor > 1.0 ? Tokens::springZoom : Tokens::springClose));
    }
    show();
  }

  void OutputZoom::movePointer(double lx, double ly, bool absolute) {
    updateScreen();
    const wlr_box box = m_frame.layoutBox();
    const auto move = [&] { m_view.movePointer(lx - box.x, ly - box.y, absolute); };
    // Following the pointer is immediate; taking the view back from the caret or focus travels.
    if (!m_view.followsPointer()) {
      glide(move);
      return;
    }
    const ZoomPlacement before = m_view.place(shown());
    move();
    if (magnifies() && before != m_view.place(shown())) {
      redraw();
    }
  }

  void OutputZoom::warpPointer(double lx, double ly) {
    updateScreen();
    const wlr_box box = m_frame.layoutBox();
    glide([&] { m_view.warpPointer(lx - box.x, ly - box.y); });
  }

  void OutputZoom::follow(const wlr_fbox& rect) {
    updateScreen();
    const wlr_box box = m_frame.layoutBox();
    glide([&] {
      m_view.follow({.x = rect.x - box.x, .y = rect.y - box.y, .width = rect.width, .height = rect.height});
    });
  }

  ZoomPlacement OutputZoom::placement() const {
    const wlr_box box = m_frame.layoutBox();
    if (!magnifies()) {
      const ZoomRect screen{.x = 0, .y = 0, .width = double(box.width), .height = double(box.height)};
      return {.source = screen, .dest = screen};
    }
    ZoomPlacement shownNow = m_view.place(shown());
    const auto move = [](double value, const AnimatedValue& offset, double size, double screen) {
      return std::max(0.0, std::min(value + offset.current(), screen - size));
    };
    ZoomRect& source = shownNow.source;
    ZoomRect& dest = shownNow.dest;
    source.x = move(source.x, m_offset[0], source.width, box.width);
    source.y = move(source.y, m_offset[1], source.height, box.height);
    dest.x = move(dest.x, m_offset[2], dest.width, box.width);
    dest.y = move(dest.y, m_offset[3], dest.height, box.height);
    return shownNow;
  }

  void OutputZoom::contentAt(double& lx, double& ly) const {
    if (!magnifies()) {
      return;
    }
    const wlr_box box = m_frame.layoutBox();
    double x = lx - box.x;
    double y = ly - box.y;
    placement().contentAt(x, y);
    lx = box.x + x;
    ly = box.y + y;
  }

  bool OutputZoom::hasActiveAnimations() const {
    return m_log.animating() || std::ranges::any_of(m_offset, [](const AnimatedValue& o) { return o.animating(); });
  }

  bool OutputZoom::tickAnimations(double nowMsec) {
    bool moved = false;
    if (m_log.tick(nowMsec)) {
      static_cast<void>(m_log.finishSpringTail(m_frame.layoutBox().width));
      moved = true;
    }
    for (AnimatedValue& offset : m_offset) {
      if (offset.tick(nowMsec)) {
        static_cast<void>(offset.finishSpringTail(1.0));
        moved = true;
      }
    }
    if (!moved) {
      return false;
    }
    show();
    return hasActiveAnimations();
  }

  void OutputZoom::redraw() {
    m_model.animation.wake();
    if (magnifies()) {
      // Nothing of the scene changed: the frame draws only what its buffer still misses, then the magnifying pass.
      wlr_output_schedule_frame(m_frame.wlr());
    }
  }

  void OutputZoom::show() {
    const bool magnified = magnifies();
    if (magnified != m_magnified) {
      m_magnified = magnified;
      // The cursor is drawn into the frame so it is magnified with everything under it.
      wlr_output_lock_software_cursors(m_frame.wlr(), magnified);
      m_frame.applyDirectScanoutConfig();
      if (!magnified && m_swapchain != nullptr) {
        wlr_swapchain_destroy(std::exchange(m_swapchain, nullptr));
      }
      wlr_damage_ring_add_whole(&m_frame.sceneOutput()->damage_ring);
    }
    m_model.animation.wake();
    wlr_output_schedule_frame(m_frame.wlr());
  }

  std::optional<ZoomFrame> OutputZoom::draw(wlr_output_state& state) {
    wlr_output* output = m_frame.wlr();
    if (!magnifies()
        || shown() <= 1.0
        || output->swapchain == nullptr
        || (state.committed & WLR_OUTPUT_STATE_BUFFER) == 0
        || state.buffer == nullptr) {
      return std::nullopt;
    }
    m_model.ports.magnifier->settle(m_output);
    updateScreen();
    const int width = output->swapchain->width;
    const int height = output->swapchain->height;
    if (m_swapchain != nullptr && (m_swapchain->width != width || m_swapchain->height != height)) {
      wlr_swapchain_destroy(std::exchange(m_swapchain, nullptr));
    }
    if (m_swapchain == nullptr) {
      m_swapchain = wlr_swapchain_create(output->allocator, width, height, &output->swapchain->format);
    }
    ZoomFrame frame{.placement = placement(), .lens = lens(), .plain = nullptr};
    wlr_buffer* target = m_swapchain != nullptr ? wlr_swapchain_acquire(m_swapchain) : nullptr;
    if (target == nullptr || !render(target, state.buffer, frame.placement)) {
      if (target != nullptr) {
        wlr_buffer_unlock(target);
      }
      kLog.warn("{}: the magnified frame could not be drawn; showing it unmagnified", output->name);
      return std::nullopt;
    }
    frame.plain.reset(wlr_buffer_lock(state.buffer));
    wlr_output_state_set_buffer(&state, target);
    // Every magnified pixel can change; the scene damage is in unzoomed coordinates.
    pixman_region32_t whole;
    pixman_region32_init_rect(&whole, 0, 0, target->width, target->height);
    wlr_output_state_set_damage(&state, &whole);
    pixman_region32_fini(&whole);
    wlr_buffer_unlock(target);
    return frame;
  }

  bool OutputZoom::render(wlr_buffer* target, wlr_buffer* plain, const ZoomPlacement& shownNow) const {
    wlr_output* output = m_frame.wlr();
    wlr_renderer* renderer = m_model.device.renderer();
    // The screen magnifies what it shows. A frame that holds a capture copy is magnified twice, so that captures of
    // the magnified frame (a mirror's) read the copy magnified.
    wlr_texture* texture = fx_texture_from_buffer_as_shown(renderer, plain);
    wlr_texture* captured =
        fx_buffer_has_capture_copy(renderer, plain) ? wlr_texture_from_buffer(renderer, plain) : nullptr;
    wlr_buffer_pass_options options{};
    // Both read back without the display's color profile, so the magnified frame gets it here.
    options.color_transform = m_frame.displayTransform(m_frame.hdrActive());
    wlr_render_pass* pass = texture != nullptr ? wlr_renderer_begin_buffer_pass(renderer, target, &options) : nullptr;
    if (pass == nullptr) {
      if (texture != nullptr) {
        wlr_texture_destroy(texture);
      }
      if (captured != nullptr) {
        wlr_texture_destroy(captured);
      }
      return false;
    }
    fx_render_pass_capture_untransformed(pass);
    const double scale = output->scale;
    int screenWidth = 0;
    int screenHeight = 0;
    wlr_output_transformed_resolution(output, &screenWidth, &screenHeight);
    const wl_output_transform toBuffer = wlr_output_transform_invert(output->transform);
    // Logical screen coordinates to the buffer's, which a rotated output turns.
    const auto sourceBox = [&](const ZoomRect& rect) {
      wlr_fbox box{
          .x = rect.x * scale, .y = rect.y * scale, .width = rect.width * scale, .height = rect.height * scale
      };
      wlr_fbox_transform(&box, &box, toBuffer, screenWidth, screenHeight);
      return box;
    };
    const auto pixelBox = [&](const wlr_box& box) {
      wlr_box turned{};
      wlr_box_transform(&turned, &box, toBuffer, screenWidth, screenHeight);
      return turned;
    };
    const ZoomRect& dest = shownNow.dest;
    const wlr_box window{
        static_cast<int>(std::lround(dest.x * scale)), static_cast<int>(std::lround(dest.y * scale)),
        static_cast<int>(std::lround(dest.width * scale)), static_cast<int>(std::lround(dest.height * scale))
    };

    const auto draw = [&](wlr_texture* from) {
      wlr_render_texture_options content{};
      content.texture = from;
      content.filter_mode = WLR_SCALE_FILTER_BILINEAR;
      content.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
      content.dst_box = {.x = 0, .y = 0, .width = target->width, .height = target->height};
      if (!lens()) {
        content.src_box = sourceBox(shownNow.source);
        wlr_render_pass_add_texture(pass, &content);
        return;
      }
      wlr_render_pass_add_texture(pass, &content);

      const auto pixels = [scale](double length) { return static_cast<int>(std::lround(length * scale)); };
      fx_magnified_window lensWindow{};
      lensWindow.texture = from;
      lensWindow.src = sourceBox(shownNow.source);
      lensWindow.dst = pixelBox(window);
      lensWindow.corner_radius = pixels(scaledRadius(Tokens::componentZoomRadius));
      lensWindow.ring = pixels(scaledChrome(Tokens::componentZoomRing));
      lensWindow.ring_color = premultipliedColor(tokenColor(Tokens::componentZoomRingColor));
      const ShadowStyle style = shadowStyle(Tokens::elevationE3);
      const auto shadow = [&](size_t index, int blur, int offsetY, ShadowOpacity opacity) {
        // The light comes from the screen's top, whichever way the buffer is turned.
        wlr_box moved = window;
        moved.y += pixels(scaledChrome(offsetY));
        const wlr_box turned = pixelBox(moved);
        lensWindow.shadows[index].blur = pixels(scaledChrome(blur));
        lensWindow.shadows[index].offset_x = turned.x - lensWindow.dst.x;
        lensWindow.shadows[index].offset_y = turned.y - lensWindow.dst.y;
        lensWindow.shadows[index].color = premultipliedColor(schemeShadowColor(opacity));
      };
      shadow(0, style.softness, style.offsetY, style.opacity);
      shadow(1, style.contactSoftness, style.contactOffsetY, style.contactOpacity);
      fx_render_pass_add_magnified_window(pass, &lensWindow);
    };
    if (captured != nullptr) {
      draw(captured);
      // A failure leaves the magnified frame without a copy, which noteFrame reads as one captures may not have.
      (void)fx_render_pass_keep_capture_copy(pass);
    }
    draw(texture);
    const bool ok = wlr_render_pass_submit(pass);
    wlr_texture_destroy(texture);
    if (captured != nullptr) {
      wlr_texture_destroy(captured);
    }
    return ok;
  }

} // namespace andromeda
