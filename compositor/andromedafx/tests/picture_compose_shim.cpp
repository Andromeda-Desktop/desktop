#include "render/core/picture_compose.h"
#include "sdr_pq_picture.h"

#include <cstddef>

extern "C" void
compose_pq_picture(const uint32_t* words, int width, int height, float sdr_white, bool gamma22, uint8_t* rgba) {
  const picture::Source source{
      .width = width,
      .height = height,
      .encoding = picture::Encoding::Pq,
      .sdrWhite = sdr_white,
      .sdrCurve = gamma22 ? picture::SdrCurve::Gamma22 : picture::SdrCurve::Srgb,
  };
  const picture::Pixels pixels{
      .data = reinterpret_cast<const std::uint8_t*>(words),
      .stride = static_cast<std::size_t>(width) * 4U,
      .order = picture::PixelOrder::Rgba1010102,
  };
  const picture::Box whole{.x = 0, .y = 0, .width = width, .height = height};
  const picture::Layout layout{
      .width = width, .height = height, .layers = {{.source = 0, .part = whole, .target = whole}}
  };
  picture::composeCpu(
      layout, {&source, 1}, {&pixels, 1},
      {rgba, static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U}
  );
}
