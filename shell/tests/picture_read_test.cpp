// The GPU read back of a PQ source gives the picture composeCpu() gives, for each SDR curve.
#include "render/backend/render_backend.h"
#include "render/core/picture_compose.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <GLES3/gl3.h>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <unistd.h>
#include <vector>

TEST_MAIN(picture_read) {
  constexpr int kWidth = 64;
  constexpr int kHeight = 32;
  constexpr std::size_t kPixels = static_cast<std::size_t>(kWidth) * kHeight;
  constexpr std::size_t kGrays = 1024;

  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  TEST_CHECK(context.backend().makeCurrentNoSurface());
  TEST_CHECK(context.backend().canReadPictures());

  // Every 10-bit gray code, then colours all over the cube.
  std::vector<std::uint32_t> words(kPixels);
  std::uint32_t random = 1;
  for (std::size_t i = 0; i < kPixels; ++i) {
    random = random * 1664525U + 1013904223U;
    const auto gray = static_cast<std::uint32_t>(i % kGrays);
    words[i] = 0xC0000000U | (i < kGrays ? gray | (gray << 10U) | (gray << 20U) : random >> 2U);
  }
  GLuint texture = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexImage2D(
      GL_TEXTURE_2D, 0, GL_RGB10_A2, kWidth, kHeight, 0, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, words.data()
  );
  TEST_CHECK(glGetError() == GL_NO_ERROR);

  const picture::Box whole{.x = 0, .y = 0, .width = kWidth, .height = kHeight};
  const picture::Layout layout{
      .width = kWidth, .height = kHeight, .layers = {{.source = 0, .part = whole, .target = whole}}
  };
  const picture::Pixels pixels{
      .data = reinterpret_cast<const std::uint8_t*>(words.data()),
      .stride = static_cast<std::size_t>(kWidth) * 4U,
      .order = picture::PixelOrder::Rgba1010102,
  };
  const TextureId id(texture);

  for (const auto curve : {picture::SdrCurve::Srgb, picture::SdrCurve::Gamma22}) {
    const picture::Source source{
        .width = kWidth,
        .height = kHeight,
        .encoding = picture::Encoding::Pq,
        .sdrWhite = 203.0F,
        .sdrCurve = curve,
    };
    std::vector<std::uint8_t> expected(kPixels * 4U);
    picture::composeCpu(layout, {&source, 1}, {&pixels, 1}, expected);

    auto read = context.backend().readPicture(layout, {&source, 1}, {&id, 1});
    TEST_CHECK(read != nullptr);
    if (const int fence = read->takeFence(); fence >= 0) {
      ::close(fence);
    }
    const auto drawn = read->map();
    TEST_CHECK(drawn.size() == expected.size());
    int worst = 0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
      worst = std::max(worst, std::abs(static_cast<int>(drawn[i]) - static_cast<int>(expected[i])));
    }
    TEST_CHECK(worst <= 1);
  }
  glDeleteTextures(1, &texture);
  return 0;
}
