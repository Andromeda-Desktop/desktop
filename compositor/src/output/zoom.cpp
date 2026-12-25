#include "output/zoom.h"

#include "config/config.h"
#include "output/output.h"
#include "server/server.h"

#include <algorithm>
#include <andromedafx/render/color_profile.h>
#include <cmath>

namespace andromeda {

  ZoomMotion::ZoomMotion(Server& server, Output& output) : m_server(server), m_output(output) {
    m_server.registerAnimatable(this);
  }

  ZoomMotion::~ZoomMotion() { m_server.unregisterAnimatable(this); }

  void ZoomMotion::to(double factor) {
    m_target = factor;
    const double target = std::log(factor);
    if (!config().animation.enabled || config().appearance.reduceMotion) {
      m_log.snap(target);
      return;
    }
    // Leaving the magnifier must not bounce against the whole screen.
    m_log.steerSpring(target, motionSpring(factor > 1.0 ? Tokens::springZoom : Tokens::springClose));
  }

  double ZoomMotion::shown() const { return m_log.animating() ? std::max(1.0, std::exp(m_log.current())) : m_target; }

  bool ZoomMotion::tickAnimations(double nowMsec) {
    if (!m_log.tick(nowMsec)) {
      return false;
    }
    static_cast<void>(m_log.finishSpringTail(m_output.layoutBox().width));
    m_output.showZoom();
    return m_log.animating();
  }

  wlr_fbox zoomBox(double pointerX, double pointerY, double width, double height, double factor) {
    const double w = width / factor;
    const double h = height / factor;
    return {
        .x = std::clamp(pointerX - (w / 2.0), 0.0, width - w),
        .y = std::clamp(pointerY - (h / 2.0), 0.0, height - h),
        .width = w,
        .height = h,
    };
  }

  bool renderZoom(
      wlr_renderer* renderer, wlr_swapchain* swapchain, wlr_output_state& state, const wlr_fbox& box, float scale,
      wlr_color_transform* display
  ) {
    if ((state.committed & WLR_OUTPUT_STATE_BUFFER) == 0 || state.buffer == nullptr) {
      return false;
    }
    wlr_texture* frame = wlr_texture_from_buffer(renderer, state.buffer);
    if (frame == nullptr) {
      return false;
    }
    wlr_buffer* target = wlr_swapchain_acquire(swapchain);
    if (target == nullptr) {
      wlr_texture_destroy(frame);
      return false;
    }
    wlr_buffer_pass_options options{};
    options.color_transform = display;
    wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(renderer, target, &options);
    bool ok = pass != nullptr;
    if (ok) {
      fx_render_pass_capture_untransformed(pass);
      wlr_render_texture_options image{};
      image.texture = frame;
      image.src_box = {
          .x = box.x * scale,
          .y = box.y * scale,
          .width = box.width * scale,
          .height = box.height * scale,
      };
      image.dst_box = {.x = 0, .y = 0, .width = target->width, .height = target->height};
      image.filter_mode = WLR_SCALE_FILTER_BILINEAR;
      wlr_render_pass_add_texture(pass, &image);
      ok = wlr_render_pass_submit(pass);
    }
    wlr_texture_destroy(frame);
    if (ok) {
      wlr_output_state_set_buffer(&state, target);
      // Every magnified pixel can change; the scene damage is in unzoomed coordinates.
      pixman_region32_t whole;
      pixman_region32_init_rect(&whole, 0, 0, target->width, target->height);
      wlr_output_state_set_damage(&state, &whole);
      pixman_region32_fini(&whole);
    }
    wlr_buffer_unlock(target);
    return ok;
  }

} // namespace andromeda
