#include "core/deferred_call.h"
#include "core/files/directory_watcher.h"
#include "core/files/file_watcher.h"
#include "render/core/image_encoder.h"
#include "render/programs/wallpaper_sampling_glsl.h"
#include "shell/auth/clock_depth.h"
#include "wallpaper/depth_front.h"
#include "wallpaper/wallpaper_depth.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <optional>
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

  struct Area {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
  };
  constexpr int kFaceW = 40;
  constexpr int kFaceH = 20;
  // Two digits of 200 pixels each, and a dot of 4 between them.
  constexpr Area kFirst{2, 0, 12, 20};
  constexpr Area kSecond{22, 0, 32, 20};
  constexpr Area kDot{16, 4, 18, 6};

  void paint(std::vector<std::uint8_t>& plane, std::initializer_list<Area> areas, std::uint8_t value) {
    for (const Area& area : areas) {
      for (int y = area.top; y < area.bottom; ++y) {
        for (int x = area.left; x < area.right; ++x) {
          plane[static_cast<std::size_t>(y * kFaceW + x)] = value;
        }
      }
    }
  }

  // A clock face with these parts inked.
  GlassCoverage face(std::initializer_list<Area> parts) {
    GlassCoverage out{.alpha = std::vector<std::uint8_t>(kFaceW * kFaceH, 0), .pixelWidth = kFaceW,
                      .pixelHeight = kFaceH, .width = kFaceW, .height = kFaceH};
    paint(out.alpha, parts, 255);
    return out;
  }

  std::vector<std::uint8_t> over(std::initializer_list<Area> areas) {
    std::vector<std::uint8_t> front(kFaceW * kFaceH, 0);
    paint(front, areas, 255);
    return front;
  }

  void theTimeStaysReadable() {
    const std::array time{face({kFirst, kSecond, kDot})};
    const auto readable = [&time](const std::vector<std::uint8_t>& front) { return depthFrontReadable(time, front); };
    // 65 % of a digit may be hidden, and 45 % of both (180 of 400 pixels).
    TEST_CHECK(readable(over({{0, 7, 14, 20}})));
    TEST_CHECK(!readable(over({{0, 6, 14, 20}})));
    TEST_CHECK(readable(over({{0, 9, 14, 20}, {20, 13, 34, 20}})));
    TEST_CHECK(!readable(over({{0, 9, 14, 20}, {20, 12, 34, 20}})));
    // A soft rim counts by its strength.
    for (const auto& [strength, stays] : {std::pair{127, true}, std::pair{128, false}}) {
      auto front = over({{0, 8, 14, 20}});
      paint(front, {{0, 6, 14, 8}}, static_cast<std::uint8_t>(strength));
      TEST_CHECK(readable(front) == stays);
    }
    // Only what the time covers counts.
    TEST_CHECK(readable(over({{33, 0, 40, 20}, {12, 0, 16, 20}})));
    // The dots between the hours and the minutes may go behind something whole.
    TEST_CHECK(readable(over({kDot})));

    // A digit or two cut in pieces is depth; three digits, or four pieces, read as damage.
    TEST_CHECK(readable(over({{0, 8, 34, 13}})));
    TEST_CHECK(readable(over({{0, 5, 14, 7}, {0, 12, 14, 15}})));
    TEST_CHECK(!readable(over({{0, 4, 14, 6}, {0, 9, 14, 11}, {0, 14, 14, 16}})));
    // Thin things may cross them all, here with 15 % of each.
    TEST_CHECK(readable(over({{0, 4, 34, 5}, {0, 9, 34, 10}, {0, 14, 34, 15}})));
    const std::array three{face({{0, 0, 10, 20}, {14, 0, 24, 20}, {28, 0, 38, 20}})};
    TEST_CHECK(depthFrontReadable(three, over({{0, 8, 26, 13}})));
    TEST_CHECK(!depthFrontReadable(three, over({{0, 8, 40, 13}})));

    // The answer is for every time: each of these hides 40 %, but the time of one's first digit and the other's second
    // hides 55 %.
    const GlassCoverage tallFirst = face({kFirst, {22, 0, 32, 10}});
    const GlassCoverage tallSecond = face({{2, 0, 12, 10}, kSecond});
    const auto low = over({{0, 9, 34, 20}});
    TEST_CHECK(depthFrontReadable(std::array{tallFirst}, low));
    TEST_CHECK(depthFrontReadable(std::array{tallSecond}, low));
    TEST_CHECK(!depthFrontReadable(std::array{tallFirst, tallSecond}, low));
    TEST_CHECK(!depthFrontReadable({}, low));
  }

  // A row of 100 fully covered pixels.
  GlassCoverage row() {
    return {.alpha = std::vector<std::uint8_t>(100, 255), .pixelWidth = 100, .pixelHeight = 1, .width = 100,
            .height = 1};
  }

  std::vector<std::uint8_t> hiding(int from, int count, std::uint8_t strength = 255) {
    std::vector<std::uint8_t> front(100, 0);
    for (int x = from; x < from + count; ++x) {
      front[static_cast<std::size_t>(x)] = strength;
    }
    return front;
  }

  void aWashIsNoFront() {
    // Nothing is covered, so only the look of the front counts.
    GlassCoverage clock = row();
    std::ranges::fill(clock.alpha, 0);
    const auto readable = [&clock](const std::vector<std::uint8_t>& front) {
      return depthFrontReadable(std::array{clock}, front);
    };
    TEST_CHECK(!readable(hiding(60, 20, 128)));
    TEST_CHECK(readable(hiding(60, 20)));

    // 43 solid pixels and a wash elsewhere: 7 of 50 is 14 %, 8 of 51 is more.
    for (const auto& [wash, readable] : {std::pair{7, true}, std::pair{8, false}}) {
      auto front = hiding(0, 43);
      for (int x = 60; x < 60 + wash; ++x) {
        front[static_cast<std::size_t>(x)] = 128;
      }
      TEST_CHECK(depthFrontReadable(std::array{clock}, front) == readable);
    }

    // Four soft pixels after a solid run are a wash at one pixel per px, an edge's rim at two.
    auto rimmed = hiding(0, 20);
    for (std::size_t x = 20; x < 24; ++x) {
      rimmed[x] = 128;
    }
    TEST_CHECK(!depthFrontReadable(std::array{clock}, rimmed));
    clock.width = 50;
    TEST_CHECK(depthFrontReadable(std::array{clock}, rimmed));
  }

  void specksAreFilled() {
    // Dark ground on the left, a bright thing in front on the right; drawn one to one.
    constexpr int kW = 64;
    constexpr int kH = 48;
    DepthMask of{.pixels = std::vector<std::uint8_t>(static_cast<std::size_t>(kW * kH) * 4), .width = kW, .height = kH,
                 .sourceWidth = kW, .sourceHeight = kH};
    const auto paint = [&of](int x, int y, bool thing) {
      const auto at = static_cast<std::size_t>(y * kW + x) * 4;
      of.pixels[at] = of.pixels[at + 1] = of.pixels[at + 2] = thing ? 200 : 40;
      of.pixels[at + 3] = thing ? 255 : 0;
    };
    for (int y = 0; y < kH; ++y) {
      for (int x = 0; x < kW; ++x) {
        paint(x, y, x >= 32);
      }
    }
    // One ground pixel inside the thing, one of the thing's out in the ground, and a slot too large to be noise.
    paint(34, 10, false);
    paint(29, 20, true);
    for (int y = 30; y < 38; ++y) {
      paint(34, y, false);
      paint(35, y, false);
    }
    const DepthView one{.screenWidth = kW, .screenHeight = kH};
    const DepthBox all{.x = 0, .y = 0, .width = kW, .height = kH, .pixelWidth = kW, .pixelHeight = kH};
    const auto front = cropDepthFront(of, one, all);
    TEST_CHECK(front.size() == static_cast<std::size_t>(kW * kH));
    const auto pixel = [&front](int x, int y) { return front[static_cast<std::size_t>(y * kW + x)]; };
    TEST_CHECK(pixel(34, 10) == 255);
    TEST_CHECK(pixel(29, 20) == 0);
    TEST_CHECK(pixel(34, 33) <= 25);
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

  // A box of the prepared screen is what a cut of the picture there gives, in and outside the screen.
  void theScreenIsCutAnywhere() {
    DepthMask mask{.width = 480, .height = 270, .sourceWidth = 480, .sourceHeight = 270};
    for (int y = 0; y < mask.height; ++y) {
      for (int x = 0; x < mask.width; ++x) {
        const bool front = std::hypot(static_cast<float>(x - 240), static_cast<float>(y - 150)) < 70.0F;
        const auto grey = static_cast<std::uint8_t>(front ? 40 : 200);
        mask.pixels.insert(mask.pixels.end(), {grey, grey, grey, static_cast<std::uint8_t>(front ? 255 : 0)});
      }
    }
    const DepthView view{.screenWidth = 960, .screenHeight = 540, .fillMode = WallpaperFillMode::Crop};
    const DepthScreen screen = depthScreen(mask, view, 1.0F);
    TEST_CHECK(screen.width == 960 && screen.height == 540);
    for (const auto& [x, y] : {std::pair{300, 200}, std::pair{411, 97}, std::pair{-50, 300}, std::pair{800, 450}}) {
      const DepthBox box{.x = x, .y = y, .width = 260, .height = 180, .pixelWidth = 260, .pixelHeight = 180};
      const auto whole = cropDepthFront(mask, view, box);
      const auto cut = screen.crop(box);
      TEST_CHECK(cut.empty() == whole.empty());
      std::size_t apart = 0;
      for (std::size_t at = 0; at < cut.size(); ++at) {
        apart += std::abs(int{cut[at]} - int{whole[at]}) > 64 ? 1 : 0;
      }
      TEST_CHECK(apart * 200 <= std::max<std::size_t>(cut.size(), 1));
    }
    // The disc is 140 of 480 across: whole in the first box, out of the second, and its left half in the third.
    const auto hidden = [&screen](int x, int y, int side) {
      return screen.hidden({.x = x, .y = y, .width = side, .height = side, .pixelWidth = 0, .pixelHeight = 0});
    };
    TEST_CHECK(std::abs(hidden(340, 160, 280) - 0.785F) < 0.05F);
    TEST_CHECK(hidden(0, 0, 100) == 0.0F && hidden(-400, -400, 200) == 0.0F);
    TEST_CHECK(std::abs(hidden(200, 160, 280) - 0.39F) < 0.05F);
    TEST_CHECK(depthScreen(mask, view, 8.0F).width == 2560);
    TEST_CHECK(screen.crop({.x = 0, .y = 0, .width = 50, .height = 50, .pixelWidth = 50, .pixelHeight = 50}).empty());
  }

  // A hair off the subject's edge stands in front, the picture between two hairs does not.
  void strandsStandInFront() {
    constexpr int kStep = 32;
    constexpr int kHair = kDown / 2;
    const auto front = refined(
        [](int x, int y) { return x < kStep || (y == kHair && x < kStep + 4) ? 40 : 200; },
        [](int x, int) { return x < kStep ? 255 : 0; }
    );
    TEST_CHECK(pixelOf(front, kStep + 2, kHair) >= 200);
    TEST_CHECK(pixelOf(front, kStep + 2, kHair - 2) <= 25);
    TEST_CHECK(pixelOf(front, kStep + 2, kHair + 2) <= 25);
    TEST_CHECK(pixelOf(front, kStep - 6, kHair) >= 230);
  }

  void aFrontShadesTheGlass() {
    constexpr int kSide = 60;
    std::vector<std::uint8_t> alpha(static_cast<std::size_t>(kSide * kSide), 0);
    for (int y = 20; y < 30; ++y) {
      for (int x = 0; x < kSide; ++x) {
        alpha[static_cast<std::size_t>(y * kSide + x)] = 255;
      }
    }
    const auto pixels = glassFront(alpha, kSide, kSide, 1.0F);
    TEST_CHECK(pixels.size() == alpha.size());
    const auto alphaAt = [&](int y) { return pixels[static_cast<std::size_t>(y * kSide + 30)] >> 24U; };
    const auto shadeAt = [&](int y) { return pixels[static_cast<std::size_t>(y * kSide + 30)] >> 16U & 0xFFU; };
    TEST_CHECK(alphaAt(25) == 255 && alphaAt(35) == 0);
    // It falls below what casts it, further than above, and not everywhere.
    TEST_CHECK(shadeAt(34) > shadeAt(15) && shadeAt(34) > 40);
    TEST_CHECK(shadeAt(0) == 0 && shadeAt(kSide - 1) == 0);
    TEST_CHECK(glassFront({}, kSide, kSide, 1.0F).empty());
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
      TEST_CHECK(!depth.front(first, clockOver()).has_value());
      TEST_CHECK(!depth.front(second, clockOver()).has_value());
      settle();
      TEST_CHECK(ready == 1);
      auto front = depth.front(second, clockOver());
      TEST_CHECK(front.has_value() && front->size() == static_cast<std::size_t>(kWide * kHigh));
      TEST_CHECK((*front)[0] == 255 && (*front)[static_cast<std::size_t>(kWide - 1)] == 0);

      // Another box is cut at once, and so is another clock's over the same picture.
      TEST_CHECK(depth.front(second, clockOver(32))->size() == static_cast<std::size_t>(32 * kHigh));
      ClockDepth another(cache);
      TEST_CHECK(another.front(second, clockOver()) == front);
      TEST_CHECK(depth.front(second, clockOver()) == front);

      // The glass goes and returns (the password card): the cut is still there.
      TEST_CHECK(depth.front(second, GlassCoverage{})->empty());
      TEST_CHECK(depth.front(second, clockOver()) == front);
      TEST_CHECK(depth.answer() == ClockDepth::Answer::Shown);

      // However much of the time is hidden, it stays behind, and the answer says that much of it is.
      GlassCoverage hidden = clockOver(32);
      for (std::size_t at = 0; at < hidden.alpha.size(); ++at) {
        hidden.alpha[at] = at % 32 < 8 ? 255 : 0;
      }
      TEST_CHECK(depth.front(second, hidden)->size() == hidden.alpha.size());
      TEST_CHECK(depth.answer() == ClockDepth::Answer::Crowded);
      TEST_CHECK(ready == 1);

      // No mask yet: nothing in front until the owner says one may be there.
      TEST_CHECK(!depth.front(third, clockOver()).has_value());
      settle();
      TEST_CHECK(depth.front(third, clockOver())->empty());
      mask(third, topRows);
      settle();
      TEST_CHECK(depth.front(third, clockOver())->empty());
      depth.forget();
      TEST_CHECK(depth.front(third, clockOver())->empty());
      settle();
      TEST_CHECK(depth.front(third, clockOver())->size() == static_cast<std::size_t>(kWide * kHigh));
    }
    {
      // A process that is told by nobody watches for the mask.
      DirectoryWatcher directories;
      FileWatcher files(directories);
      ClockDepth depth(cache);
      depth.setFileWatcher(&files);
      int ready = 0;
      depth.setOnReady([&ready] { ++ready; });
      const ClockBackdrop late = wallpaper("late.png");
      TEST_CHECK(!depth.front(late, clockOver()).has_value());
      settle();
      TEST_CHECK(depth.front(late, clockOver())->empty());
      mask(late, topRows);
      directories.processEvents();
      settle();
      TEST_CHECK(ready == 2);
      TEST_CHECK(depth.front(late, clockOver())->size() == static_cast<std::size_t>(kWide * kHigh));
    }
    settle();
    fs::remove_all(root);
  }

} // namespace

TEST_MAIN(depth_front) {
  mappingMatchesTheShader();
  cropFollowsTheFillMode();
  theTimeStaysReadable();
  aWashIsNoFront();
  specksAreFilled();
  theEdgeFollowsThePicture();
  strandsStandInFront();
  theScreenIsCutAnywhere();
  aFrontShadesTheGlass();
  aLateResultIsDropped();
  return 0;
}
