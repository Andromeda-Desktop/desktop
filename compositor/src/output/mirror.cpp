#include "output/mirror.h"

#include "wlr.h"

#include <algorithm>
#include <andromedafx/render/color_profile.h>
#include <cmath>
#include <utility>

extern "C" {
#include <wlr/util/transform.h>
}

namespace andromeda {

  namespace {

    // Odd wl_output_transform values rotate by 90 or 270 degrees.
    bool swapsAxes(wl_output_transform transform) { return (transform & 1) != 0; }

  } // namespace

  MirrorPlacement mirrorPlacement(
      int sourceWidth, int sourceHeight, wl_output_transform sourceTransform, int targetWidth, int targetHeight,
      wl_output_transform targetTransform
  ) {
    auto [imageWidth, imageHeight] = std::pair{sourceWidth, sourceHeight};
    if (swapsAxes(sourceTransform)) {
      std::swap(imageWidth, imageHeight);
    }
    auto [viewWidth, viewHeight] = std::pair{targetWidth, targetHeight};
    if (swapsAxes(targetTransform)) {
      std::swap(viewWidth, viewHeight);
    }

    MirrorPlacement placement{.dst = {}, .transform = WL_OUTPUT_TRANSFORM_NORMAL};
    if (imageWidth <= 0 || imageHeight <= 0 || viewWidth <= 0 || viewHeight <= 0) {
      return placement;
    }
    const double fit =
        std::min(static_cast<double>(viewWidth) / imageWidth, static_cast<double>(viewHeight) / imageHeight);
    const int width = static_cast<int>(std::lround(imageWidth * fit));
    const int height = static_cast<int>(std::lround(imageHeight * fit));
    const wlr_box viewBox{
        .x = (viewWidth - width) / 2,
        .y = (viewHeight - height) / 2,
        .width = width,
        .height = height,
    };
    wlr_box_transform(&placement.dst, &viewBox, wlr_output_transform_invert(targetTransform), viewWidth, viewHeight);
    placement.transform = wlr_output_transform_compose(wlr_output_transform_invert(sourceTransform), targetTransform);
    return placement;
  }

  wlr_box mirrorInputRegion(
      const wlr_box& sourceBox, int sourceWidth, int sourceHeight, wl_output_transform sourceTransform, int targetWidth,
      int targetHeight, wl_output_transform targetTransform
  ) {
    const MirrorPlacement placement =
        mirrorPlacement(sourceWidth, sourceHeight, sourceTransform, targetWidth, targetHeight, targetTransform);
    if (wlr_box_empty(&placement.dst) || wlr_box_empty(&sourceBox)) {
      return {};
    }
    if (placement.transform != WL_OUTPUT_TRANSFORM_NORMAL) {
      return sourceBox;
    }
    const double scaleX = static_cast<double>(sourceBox.width) / placement.dst.width;
    const double scaleY = static_cast<double>(sourceBox.height) / placement.dst.height;
    return {
        .x = sourceBox.x - static_cast<int>(std::lround(placement.dst.x * scaleX)),
        .y = sourceBox.y - static_cast<int>(std::lround(placement.dst.y * scaleY)),
        .width = static_cast<int>(std::lround(targetWidth * scaleX)),
        .height = static_cast<int>(std::lround(targetHeight * scaleY)),
    };
  }

  void drawMirrorFrame(
      wlr_render_pass* pass, wlr_texture* frame, wl_output_transform sourceTransform, int targetWidth,
      int targetHeight, wl_output_transform targetTransform
  ) {
    wlr_render_rect_options background{};
    background.box = {.x = 0, .y = 0, .width = targetWidth, .height = targetHeight};
    background.color = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F};
    wlr_render_pass_add_rect(pass, &background);
    if (frame == nullptr) {
      return;
    }
    const MirrorPlacement placement = mirrorPlacement(
        static_cast<int>(frame->width), static_cast<int>(frame->height), sourceTransform, targetWidth, targetHeight,
        targetTransform
    );
    wlr_render_texture_options image{};
    image.texture = frame;
    image.dst_box = placement.dst;
    image.transform = placement.transform;
    image.filter_mode = WLR_SCALE_FILTER_BILINEAR;
    wlr_render_pass_add_texture(pass, &image);
  }

  bool renderMirrorFrame(
      wlr_output* target, wlr_renderer* renderer, wlr_buffer* frame, wl_output_transform sourceTransform,
      wlr_output_state& state, wlr_color_transform* display
  ) {
    wlr_buffer_pass_options options{};
    options.color_transform = display;
    wlr_render_pass* pass = wlr_output_begin_render_pass(target, &state, &options);
    if (pass == nullptr) {
      return false;
    }
    fx_render_pass_capture_untransformed(pass);
    // The mirror shows the screen, not what captures of the screen read.
    wlr_texture* texture = fx_texture_from_buffer_as_shown(renderer, frame);
    drawMirrorFrame(pass, texture, sourceTransform, target->width, target->height, target->transform);
    const bool ok = wlr_render_pass_submit(pass);
    if (texture != nullptr) {
      wlr_texture_destroy(texture);
    }
    return ok;
  }

} // namespace andromeda
