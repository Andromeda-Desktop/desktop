#include "core/deferred_call.h"
#include "render/core/image_encoder.h"
#include "render/programs/wallpaper_sampling_glsl.h"
#include "shell/auth/clock_depth.h"
#include "shell/wallpaper/depth_front.h"
#include "shell/wallpaper/wallpaper_depth.h"
#include "test_check.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <string>
#include <utility>
#include <vector>

namespace {

  namespace fs = std::filesystem;

  // Expected values are the formulas of calculateWallpaperUV worked by hand: screen 1000x500, picture 400x400.
  void expectUv(
      WallpaperFillMode mode, const WallpaperSpanParams& span, wallpaper_shader::Uv at, wallpaper_shader::Uv expected
  ) {
    const auto uv = wallpaper_shader::wallpaperUv(at, 1000.0F, 500.0F, 400.0F, 400.0F, mode, span);
    TEST_CHECK(std::abs(uv.u - expected.u) < 1e-5F);
    TEST_CHECK(std::abs(uv.v - expected.v) < 1e-5F);
  }

  void mappingMatchesTheShader() {
    expectUv(WallpaperFillMode::Center, {}, {0.0F, 0.0F}, {-0.75F, -0.125F});
    expectUv(WallpaperFillMode::Center, {}, {1.0F, 1.0F}, {1.75F, 1.125F});
    expectUv(WallpaperFillMode::Crop, {}, {0.0F, 0.0F}, {0.0F, 0.25F});
    expectUv(WallpaperFillMode::Crop, {}, {1.0F, 1.0F}, {1.0F, 0.75F});
    expectUv(WallpaperFillMode::Fit, {}, {0.0F, 0.0F}, {-0.5F, 0.0F});
    expectUv(WallpaperFillMode::Fit, {}, {1.0F, 1.0F}, {1.5F, 1.0F});
    expectUv(WallpaperFillMode::Stretch, {}, {0.3F, 0.8F}, {0.3F, 0.8F});
    expectUv(WallpaperFillMode::Repeat, {}, {1.0F, 1.0F}, {2.5F, 1.25F});
    // A span with no size is drawn as crop.
    expectUv(WallpaperFillMode::Span, {}, {1.0F, 1.0F}, {1.0F, 0.75F});
    const WallpaperSpanParams right{
        .offsetX = 1000.0F,
        .offsetY = 0.0F,
        .monitorWidth = 1000.0F,
        .monitorHeight = 500.0F,
        .totalWidth = 2000.0F,
        .totalHeight = 500.0F,
    };
    expectUv(WallpaperFillMode::Span, right, {0.0F, 0.0F}, {0.5F, 0.375F});
    expectUv(WallpaperFillMode::Span, right, {1.0F, 1.0F}, {1.0F, 0.625F});
  }

  // A 4x4 mask of a plain 400x400 picture: `in` says which of its pixels stand in front.
  template <class In> DepthMask mask(In in) {
    DepthMask out{.pixels = std::vector<std::uint8_t>(64, 128), .width = 4, .height = 4, .sourceWidth = 400,
                  .sourceHeight = 400};
    for (int y = 0; y < 4; ++y) {
      for (int x = 0; x < 4; ++x) {
        out.pixels[static_cast<std::size_t>(y * 4 + x) * 4 + 3] = in(x, y) ? 255 : 0;
      }
    }
    return out;
  }

  // What the mapping puts at each of the box's pixels, before the edge is refined.
  std::vector<std::uint8_t> mapped(const DepthMask& of, const DepthView& view, const DepthBox& box) {
    const DepthSample sample = sampleDepth(of, view, box, 0);
    std::vector<std::uint8_t> out = sample.mask;
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i] = sample.inside[i] != 0 ? out[i] : 0;
    }
    return out;
  }

  DepthView view(WallpaperFillMode mode) { return {.screenWidth = 1000.0F, .screenHeight = 500.0F, .fillMode = mode}; }

  // The whole screen at ten pixels each way: pixel i is at screen x 50 + 100 i, y 25 + 50 i.
  constexpr DepthBox kScreen{.x = 0, .y = 0, .width = 1000, .height = 500, .pixelWidth = 10, .pixelHeight = 10};

  int at(const std::vector<std::uint8_t>& front, int x, int y) {
    TEST_CHECK(front.size() == 100);
    return front[static_cast<std::size_t>(y * 10 + x)];
  }

  void cropFollowsTheFillMode() {
    const auto everywhere = [](int, int) { return true; };
    const auto bottomHalf = [](int, int y) { return y >= 2; };
    const auto leftHalf = [](int x, int) { return x < 2; };

    // Crop shows v 0.25..0.75 of the picture, so its bottom half starts mid screen, filtered between mask rows.
    const auto cropped = mapped(mask(bottomHalf), view(WallpaperFillMode::Crop), kScreen);
    TEST_CHECK(at(cropped, 0, 0) == 0);
    TEST_CHECK(at(cropped, 0, 4) == 102);
    TEST_CHECK(at(cropped, 0, 5) == 153);
    TEST_CHECK(at(cropped, 9, 9) == 255);

    const auto fitted = mapped(mask(everywhere), view(WallpaperFillMode::Fit), kScreen);
    TEST_CHECK(at(fitted, 1, 5) == 0);
    TEST_CHECK(at(fitted, 2, 5) == 255);
    TEST_CHECK(at(fitted, 7, 5) == 255);
    TEST_CHECK(at(fitted, 8, 5) == 0);

    // Centred, the picture covers x 300..700 and y 50..450.
    const auto centred = mapped(mask(everywhere), view(WallpaperFillMode::Center), kScreen);
    TEST_CHECK(at(centred, 2, 5) == 0);
    TEST_CHECK(at(centred, 3, 5) == 255);
    TEST_CHECK(at(centred, 6, 5) == 255);
    TEST_CHECK(at(centred, 7, 5) == 0);
    TEST_CHECK(at(centred, 3, 0) == 0);
    TEST_CHECK(at(centred, 3, 1) == 255);
    TEST_CHECK(at(centred, 3, 9) == 0);

    const auto stretched = mapped(mask(leftHalf), view(WallpaperFillMode::Stretch), kScreen);
    TEST_CHECK(at(stretched, 1, 5) == 255);
    TEST_CHECK(at(stretched, 8, 5) == 0);

    // Tiles 400 px wide: x 450 is in the left half of the second tile, x 650 in its right half.
    const auto tiled = mapped(mask(leftHalf), view(WallpaperFillMode::Repeat), kScreen);
    TEST_CHECK(at(tiled, 4, 0) == 255);
    TEST_CHECK(at(tiled, 6, 0) == 0);

    DepthView span = view(WallpaperFillMode::Span);
    span.span = {
        .offsetX = 1000.0F,
        .offsetY = 0.0F,
        .monitorWidth = 1000.0F,
        .monitorHeight = 500.0F,
        .totalWidth = 2000.0F,
        .totalHeight = 500.0F,
    };
    // The right monitor shows the picture's right half: only the filtered edge of the left half reaches it.
    const auto spanned = mapped(mask(leftHalf), span, kScreen);
    TEST_CHECK(at(spanned, 0, 5) == 102);
    TEST_CHECK(at(spanned, 1, 5) == 51);
    TEST_CHECK(at(spanned, 2, 5) == 0);
    TEST_CHECK(at(spanned, 9, 5) == 0);
    span.span.offsetX = 0.0F;
    const auto other = mapped(mask(leftHalf), span, kScreen);
    TEST_CHECK(at(other, 0, 5) == 255);
    TEST_CHECK(at(other, 9, 5) == 153);

    // A box of the screen samples at its own place and density: x 225..275, inside the picture from 250 on.
    const DepthBox part{.x = 225, .y = 200, .width = 50, .height = 10, .pixelWidth = 2, .pixelHeight = 1};
    const auto edge = mapped(mask(everywhere), view(WallpaperFillMode::Fit), part);
    TEST_CHECK((edge == std::vector<std::uint8_t>{0, 255}));

    // Refined, the front still ends where the picture does.
    const auto refined = cropDepthFront(mask(everywhere), view(WallpaperFillMode::Fit), kScreen);
    TEST_CHECK(at(refined, 1, 5) == 0);
    TEST_CHECK(at(refined, 2, 5) == 255);
    TEST_CHECK(at(refined, 7, 5) == 255);
    TEST_CHECK(at(refined, 8, 5) == 0);

    TEST_CHECK(cropDepthFront(mask([](int, int) { return false; }), view(WallpaperFillMode::Crop), kScreen).empty());
  }

  constexpr int kAcross = 64;
  constexpr int kDown = 48;
  constexpr int kReach = 8;

  // Planes of kAcross x kDown: a gray picture and a coarse mask, each given pixel by pixel.
  template <class Shade, class Coarse>
  std::vector<std::uint8_t> refined(Shade shade, Coarse coarse, int radius = kReach) {
    std::vector<std::uint8_t> rgb;
    std::vector<std::uint8_t> in;
    for (int y = 0; y < kDown; ++y) {
      for (int x = 0; x < kAcross; ++x) {
        rgb.insert(rgb.end(), 3, static_cast<std::uint8_t>(shade(x, y)));
        in.push_back(static_cast<std::uint8_t>(coarse(x, y)));
      }
    }
    auto front = refineDepthFront(in, rgb, kAcross, kDown, radius);
    TEST_CHECK(front.size() == in.size());
    return front;
  }

  int pixelOf(const std::vector<std::uint8_t>& plane, int x, int y) {
    return plane[static_cast<std::size_t>(y * kAcross + x)];
  }

  void theEdgeFollowsThePicture() {
    constexpr int kStep = 32;
    const auto step = [](int x, int) { return x < kStep ? 40 : 200; };
    // A mask blurred over twelve pixels, centred two pixels left or right of the picture's edge; the larger radius
    // finds its fit on blocks of three.
    for (const auto& [off, radius] : {std::pair{-2, kReach}, std::pair{2, kReach}, std::pair{-2, 24}, std::pair{2, 24}}) {
      const auto front = refined(
          step, [off](int x, int) { return std::clamp((x - (kStep + off) + 6) * 255 / 12, 0, 255); }, radius
      );
      for (int x = 0; x < kAcross; ++x) {
        TEST_CHECK(x > kStep - 2 || pixelOf(front, x, kDown / 2) <= 25);
        TEST_CHECK(x < kStep + 1 || pixelOf(front, x, kDown / 2) >= 230);
      }
    }

    // A flat picture adds no edge: the front only rises, once, where the mask does.
    const auto flat = refined(
        [](int, int) { return 128; }, [](int x, int) { return x < kStep ? 0 : 255; }
    );
    for (int y = 0; y < kDown; ++y) {
      for (int x = 1; x < kAcross; ++x) {
        TEST_CHECK(pixelOf(flat, x, y) >= pixelOf(flat, x - 1, y));
      }
      TEST_CHECK(pixelOf(flat, kStep - 5, y) == 0 && pixelOf(flat, kStep + 4, y) == 255);
    }

    // Nor does a busy picture where the mask is the same all over, and what is nearly nothing or nearly all leaves no
    // haze.
    const auto busy = [](int x, int y) { return (x * 97 + y * 57 + x * y * 13) % 256; };
    for (const auto& [coarse, expected] : {std::pair{0, 0}, std::pair{20, 0}, std::pair{235, 255}, std::pair{255, 255}}) {
      const auto front = refined(busy, [coarse](int, int) { return coarse; });
      TEST_CHECK(std::ranges::all_of(front, [expected](int value) { return value == expected; }));
    }

    // However the picture looks, nothing is in front further than the filter's radius from the coarse mask.
    const auto block = [](int x, int y) { return x >= 24 && x < 36 && y >= 16 && y < 28 ? 255 : 20; };
    const auto front = refined(busy, block);
    bool any = false;
    for (int y = 0; y < kDown; ++y) {
      for (int x = 0; x < kAcross; ++x) {
        const bool near = x >= 24 - kReach && x < 36 + kReach && y >= 16 - kReach && y < 28 + kReach;
        TEST_CHECK(near || pixelOf(front, x, y) == 0);
        any = any || pixelOf(front, x, y) != 0;
      }
    }
    TEST_CHECK(any);
  }

  // A row of 100 fully covered pixels.
  GlassCoverage row(std::vector<GlassGlyph> glyphs) {
    return {.alpha = std::vector<std::uint8_t>(100, 255), .pixelWidth = 100, .pixelHeight = 1, .width = 100,
            .height = 1, .glyphs = std::move(glyphs)};
  }

  std::vector<std::uint8_t> hiding(int from, int count, std::uint8_t strength = 255) {
    std::vector<std::uint8_t> front(100, 0);
    for (int x = from; x < from + count; ++x) {
      front[static_cast<std::size_t>(x)] = strength;
    }
    return front;
  }

  void theTimeStaysReadable() {
    TEST_CHECK(depthFrontReadable(row({}), hiding(0, 35)));
    TEST_CHECK(!depthFrontReadable(row({}), hiding(0, 36)));

    const GlassCoverage digits = row({{0, 0, 10, 1}, {10, 0, 100, 1}});
    TEST_CHECK(depthFrontReadable(digits, hiding(0, 5)));
    TEST_CHECK(!depthFrontReadable(digits, hiding(0, 6)));
    TEST_CHECK(depthFrontReadable(digits, hiding(0, 10, 127)));
    TEST_CHECK(!depthFrontReadable(digits, hiding(0, 10, 128)));

    // Only what the digits cover counts.
    GlassCoverage sparse = row({{0, 0, 100, 1}});
    for (std::size_t x = 0; x < 60; ++x) {
      sparse.alpha[x] = 0;
    }
    TEST_CHECK(depthFrontReadable(sparse, hiding(0, 60)));
    TEST_CHECK(depthFrontReadable(sparse, hiding(0, 74)));
    TEST_CHECK(!depthFrontReadable(sparse, hiding(0, 75)));
  }

  // Runs what the workers post until none does for a while.
  void settle() {
    pollfd wake{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
    while (::poll(&wake, 1, 500) > 0) {
      DeferredCall::drainWakeFd();
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
    }
  }

  constexpr int kWide = 64;
  constexpr int kHigh = 48;

  // A PNG of kWide x kHigh: `gray` and `alpha` pixel by pixel.
  template <class Gray, class Alpha> void writePicture(const fs::path& file, Gray gray, Alpha alpha) {
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(kWide * kHigh * 4), 0);
    for (int y = 0; y < kHigh; ++y) {
      for (int x = 0; x < kWide; ++x) {
        const auto at = static_cast<std::size_t>((y * kWide + x) * 4);
        rgba[at] = rgba[at + 1] = rgba[at + 2] = static_cast<std::uint8_t>(gray(x, y));
        rgba[at + 3] = static_cast<std::uint8_t>(alpha(x, y));
      }
    }
    const auto png = encodePng(rgba.data(), kWide, kHigh);
    std::ofstream(file, std::ios::binary | std::ios::trunc)
        .write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
  }

  // The clock covers the whole picture, drawn one to one.
  GlassCoverage clockOver(int width = kWide) {
    return {.alpha = std::vector<std::uint8_t>(static_cast<std::size_t>(width * kHigh), 255), .pixelWidth = width,
            .pixelHeight = kHigh, .width = width, .height = kHigh};
  }

  void aLateResultIsDropped() {
    std::string pattern = (fs::temp_directory_path() / "depth-front-test-XXXXXX").string();
    TEST_CHECK(::mkdtemp(pattern.data()) != nullptr);
    const fs::path root = pattern;
    const fs::path cache = root / "cache";
    fs::create_directory(cache);
    const auto wallpaper = [&root](const char* name) {
      const fs::path file = root / name;
      writePicture(file, [](int, int) { return 0; }, [](int, int) { return 255; });
      return ClockBackdrop{
          .wallpaper = file.string(),
          .view = {.screenWidth = kWide, .screenHeight = kHigh, .fillMode = WallpaperFillMode::Crop},
      };
    };
    const ClockBackdrop first = wallpaper("first.png");
    const ClockBackdrop second = wallpaper("second.png");
    const ClockBackdrop third = wallpaper("third.png");
    const auto mask = [&cache](const ClockBackdrop& of, auto in) {
      const auto file = WallpaperDepth::maskFileFor(cache, of.wallpaper);
      TEST_CHECK(file.has_value());
      const auto marked = [&in](int x, int y) { return in(x, y) ? 255 : 0; };
      writePicture(WallpaperDepth::pictureFileFor(*file), [](int, int) { return 128; }, marked);
      writePicture(*file, marked, [](int, int) { return 255; });
    };
    const auto topRows = [](int, int y) { return y < 8; };
    const auto leftColumns = [](int x, int) { return x < 8; };
    mask(first, topRows);
    mask(second, leftColumns);

    {
      ClockDepth depth(cache);
      int ready = 0;
      depth.setOnReady([&ready] { ++ready; });
      TEST_CHECK(!depth.front(first, clockOver(), true).has_value());
      TEST_CHECK(!depth.front(second, clockOver(), true).has_value());
      settle();
      TEST_CHECK(ready == 1);
      auto front = depth.front(second, clockOver(), false);
      TEST_CHECK(front.has_value() && front->size() == static_cast<std::size_t>(kWide * kHigh));
      TEST_CHECK((*front)[0] == 255 && (*front)[static_cast<std::size_t>(kWide - 1)] == 0);

      // Another box: the one asked for before it comes back is of no use either.
      TEST_CHECK(!depth.front(second, clockOver(32), true).has_value());
      TEST_CHECK(!depth.front(second, clockOver(), true).has_value());
      settle();
      TEST_CHECK(ready == 2);
      TEST_CHECK(depth.front(second, clockOver(), false) == front);

      // The glass goes and returns (the password card): the cut is still there.
      TEST_CHECK(depth.front(second, GlassCoverage{}, true)->empty());
      TEST_CHECK(depth.front(second, clockOver(), true) == front);

      // No mask yet: nothing in front, and only a later time looks again.
      TEST_CHECK(!depth.front(third, clockOver(), true).has_value());
      settle();
      TEST_CHECK(depth.front(third, clockOver(), false)->empty());
      mask(third, topRows);
      TEST_CHECK(depth.front(third, clockOver(), false)->empty());
      settle();
      TEST_CHECK(depth.front(third, clockOver(), false)->empty());
      TEST_CHECK(depth.front(third, clockOver(), true)->empty());
      settle();
      TEST_CHECK(depth.front(third, clockOver(), false)->size() == static_cast<std::size_t>(kWide * kHigh));
    }
    settle();
    fs::remove_all(root);
  }

} // namespace

int main() {
  mappingMatchesTheShader();
  cropFollowsTheFillMode();
  theTimeStaysReadable();
  theEdgeFollowsThePicture();
  aLateResultIsDropped();
  return 0;
}
