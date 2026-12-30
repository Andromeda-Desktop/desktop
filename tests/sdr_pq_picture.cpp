// sRGB codes the compositor drew onto a PQ output (sdr_pq_frames.c, on standard input) come back through the shell's
// picture composer, for each SDR curve. A 10-bit PQ frame carries neutrals and bright colours to one code; a channel
// near zero next to a bright one is beyond it.
#include "compositor/andromedafx/tests/sdr_pq_frames.h"
#include "render/core/picture_compose.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace {

  bool comesBack(const sdr_pq_frame& frame) {
    const bool gamma22 = frame.gamma22 != 0;
    const picture::Source source{
        .width = SDR_PQ_WIDTH,
        .height = SDR_PQ_HEIGHT,
        .encoding = picture::Encoding::Pq,
        .sdrWhite = frame.sdr_white,
        .sdrCurve = gamma22 ? picture::SdrCurve::Gamma22 : picture::SdrCurve::Srgb,
    };
    const picture::Pixels pixels{
        .data = reinterpret_cast<const std::uint8_t*>(frame.words),
        .stride = SDR_PQ_WIDTH * 4U,
        .order = picture::PixelOrder::Rgba1010102,
    };
    const picture::Box whole{.x = 0, .y = 0, .width = SDR_PQ_WIDTH, .height = SDR_PQ_HEIGHT};
    const picture::Layout layout{
        .width = SDR_PQ_WIDTH,
        .height = SDR_PQ_HEIGHT,
        .layers = {{.source = 0, .part = whole, .target = whole}},
    };
    std::array<std::uint8_t, std::size_t{SDR_PQ_PIXELS} * 4U> rgba{};
    picture::composeCpu(layout, {&source, 1}, {&pixels, 1}, rgba);

    int worst = 0;
    std::size_t at = 0;
    for (std::size_t pixel = 0; pixel < SDR_PQ_PIXELS; ++pixel) {
      for (std::size_t channel = 0; channel < 3; ++channel) {
        const int expected = static_cast<int>((frame.codes[pixel] >> (16U - 8U * channel)) & 0xFFU);
        const int off = std::abs(static_cast<int>(rgba[pixel * 4U + channel]) - expected);
        if (off > worst) {
          worst = off;
          at = pixel;
        }
      }
    }
    if (worst > 1) {
      std::fprintf(
          stderr, "FAIL: %.16s, %s, SDR white %g: #%06X came back as #%02X%02X%02X\n", frame.set,
          gamma22 ? "gamma 2.2" : "sRGB", static_cast<double>(frame.sdr_white), frame.codes[at] & 0xFFFFFFU,
          rgba[at * 4U], rgba[at * 4U + 1U], rgba[at * 4U + 2U]
      );
    }
    return worst <= 1;
  }

} // namespace

int main() {
  bool ok = true;
  int frames = 0;
  sdr_pq_frame frame{};
  while (std::fread(&frame, sizeof(frame), 1, stdin) == 1) {
    ok = comesBack(frame) && ok;
    ++frames;
  }
  if (frames != SDR_PQ_FRAMES) {
    std::fprintf(stderr, "FAIL: %d frames arrived, expected %d\n", frames, SDR_PQ_FRAMES);
    return EXIT_FAILURE;
  }
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
