#include "look.h"

#include <algorithm>
#include <array>
#include <cstdint>

namespace markup_app {
  namespace {

    constexpr markup::AnnotationColor color(std::uint32_t rgb) {
      return {
          .r = static_cast<float>((rgb >> 16) & 0xFFU) / 255.0F,
          .g = static_cast<float>((rgb >> 8) & 0xFFU) / 255.0F,
          .b = static_cast<float>(rgb & 0xFFU) / 255.0F,
      };
    }

    // In units, at a slider's end.
    constexpr double kMostSpace = 144.0;
    constexpr double kMostCorner = 32.0;
    constexpr double kMostShadowBlur = 90.0;
    constexpr double kMostShadowDown = 36.0;
    constexpr float kMostShadowInk = 0.6F;

    // A picture of this size has marks of one pixel to a unit.
    constexpr double kUnitWidth = 960.0;
    constexpr double kUnitHeight = 640.0;

  } // namespace

  std::span<const markup::FrameBackground> backgrounds() {
    // Dusk over the sea, a wood, sand and paper: the approved picture's.
    static const std::array<markup::FrameBackground, 5> kBackgrounds{
        markup::NoBackground{},
        markup::BlendBackground{.from = color(0x32487E), .middle = color(0x7C82CC), .to = color(0xE6B29C)},
        markup::BlendBackground{.from = color(0x1F5C55), .middle = color(0x35806D), .to = color(0x57AE8E)},
        markup::BlendBackground{.from = color(0xF1E2CF), .middle = color(0xE8CDAC), .to = color(0xDDB588)},
        markup::PlainBackground{.color = color(0xF4F4F8)},
    };
    return kBackgrounds;
  }

  double unitFor(int width, int height) {
    return std::max({1.0, static_cast<double>(width) / kUnitWidth, static_cast<double>(height) / kUnitHeight});
  }

  markup::AnnotationFrame frameFor(const Look& look, double unit) {
    markup::AnnotationFrame frame{
        .shape = look.shape,
        .background = backgrounds()[std::min(look.background, backgrounds().size() - 1)],
        .space = look.space * kMostSpace * unit,
        .corner = look.corners * kMostCorner * unit,
    };
    if (look.shadow > 0.0) {
      frame.shadow = markup::FrameShadow{
          .color = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = static_cast<float>(look.shadow) * kMostShadowInk},
          .blur = look.shadow * kMostShadowBlur * unit,
          .down = look.shadow * kMostShadowDown * unit,
      };
    }
    return frame;
  }

  markup::AnnotationFrame scaled(markup::AnnotationFrame frame, double scale) {
    frame.space *= scale;
    frame.corner *= scale;
    if (frame.shadow.has_value()) {
      frame.shadow->blur *= scale;
      frame.shadow->down *= scale;
    }
    return frame;
  }

} // namespace markup_app
