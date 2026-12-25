// Background, space, corners, shadow and shape around a picture.
#include "capture/annotation_frame.h"

#include <chrono>
#include <cstdlib>
#include <format>
#include <print>
#include <string>
#include <tuple>
#include <utility>

using namespace capture;

namespace {

  int g_failures = 0;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      std::println(stderr, "FAIL {}", what);
    }
  }

  // Every pixel says where it is.
  ScreencopyImage numbered(int width, int height) {
    ScreencopyImage image{.width = width, .height = height, .yInvert = false, .rgba = {}};
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        image.rgba.insert(
            image.rgba.end(),
            {static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(y),
             static_cast<std::uint8_t>((x / 256) + (y / 256)), 255}
        );
      }
    }
    return image;
  }

  const std::uint8_t* at(const ScreencopyImage& image, int x, int y) {
    return image.rgba.data()
        + (((static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width)) + static_cast<std::size_t>(x)) * 4U);
  }

  constexpr AnnotationColor kWhite{.r = 1.0F, .g = 1.0F, .b = 1.0F, .a = 1.0F};
  constexpr AnnotationColor kBlack{.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F};

  void testLayout() {
    for (const auto& [width, height] : {std::pair{1920, 1080}, {300, 900}, {1, 1}, {801, 601}, {3840, 2160}}) {
      for (const double space : {0.0, 64.0}) {
        for (const auto& [shape, across, down] :
             {std::tuple{FrameShape::Square, 1, 1}, {FrameShape::FourThree, 4, 3}, {FrameShape::SixteenNine, 16, 9}}) {
          const FrameLayout l =
              layoutFrame(width, height, {.shape = shape, .background = {}, .space = space, .corner = 0, .shadow = {}});
          const std::string name = std::format("{}x{}, space {}, {}:{}", width, height, space, across, down);
          check(std::abs((l.width * down) - (l.height * across)) < std::max(across, down), name + ": the shape");
          check(l.x >= space && l.y >= space, name + ": the space");
          check(
              l.width - l.x - width >= space && l.height - l.y - height >= space, name + ": the space on the far sides"
          );
          check(
              l.x == static_cast<int>(space) || l.y == static_cast<int>(space), name + ": no more than the shape needs"
          );
        }
        const FrameLayout same =
            layoutFrame(width, height, {.shape = {}, .background = {}, .space = space, .corner = 0, .shadow = {}});
        check(
            same.width == width + (2 * static_cast<int>(space)) && same.x == same.y,
            "as is: the same space on every side"
        );
      }
    }
  }

  void testPicture() {
    const ScreencopyImage picture = numbered(300, 200);
    const ScreencopyImage bare = applyFrame(picture, {});
    check(bare.rgba == picture.rgba, "no frame changes nothing");

    const AnnotationFrame frame{
        .shape = FrameShape::SixteenNine,
        .background = PlainBackground{kWhite},
        .space = 40,
        .corner = 20,
        .shadow = FrameShadow{.color = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.5F}, .blur = 30, .down = 10},
    };
    const ScreencopyImage out = applyFrame(picture, frame);
    const FrameLayout l = layoutFrame(300, 200, frame);
    check(out.width == l.width && out.height == l.height, "the size of the layout");
    int moved = 0;
    for (int y = 0; y < 200; ++y) {
      for (int x = 20; x < 280; ++x) {
        const std::uint8_t* p = at(out, l.x + x, l.y + y);
        moved += p[0] == static_cast<std::uint8_t>(x) && p[1] == y ? 0 : 1;
      }
    }
    check(moved == 0, "the picture is kept pixel for pixel");
    check(at(out, 0, 0)[0] >= 250 && at(out, 0, 0)[3] == 255, "the background reaches the corner");
    const std::uint8_t* corner = at(out, l.x, l.y);
    check(corner[0] == corner[1] && corner[1] == corner[2] && corner[0] > 150, "a round corner shows the background");
    const int below = at(out, l.x + 150, l.y + 200 + 5)[0];
    const int above = at(out, l.x + 150, l.y - 6)[0];
    check(below < above && above < 255, "the shadow falls down");
    int last = below;
    for (int y = l.y + 206; y < out.height; ++y) {
      const int next = at(out, l.x + 150, y)[0];
      check(next >= last, "the shadow fades without a step");
      last = next;
    }

    ScreencopyImage flipped = picture;
    flipped.yInvert = true;
    const ScreencopyImage turned = applyFrame(flipped, frame);
    check(at(turned, l.x + 150, l.y)[1] == 199, "a picture stored bottom row first is turned");
  }

  void testBackgrounds() {
    const ScreencopyImage picture = numbered(100, 100);
    const ScreencopyImage none =
        applyFrame(picture, {.shape = {}, .background = {}, .space = 30, .corner = 10, .shadow = {}});
    check(at(none, 0, 0)[3] == 0 && at(none, 30, 30)[3] == 0, "without a background the space is see-through");
    const ScreencopyImage blend = applyFrame(
        picture, {.shape = {}, .background = BlendBackground{kBlack, kWhite}, .space = 30, .corner = 0, .shadow = {}}
    );
    check(at(blend, 0, 0)[0] < 8 && at(blend, 159, 159)[0] > 247, "a blend goes from corner to corner");
    check(std::abs(at(blend, 159, 0)[0] - at(blend, 0, 159)[0]) <= 2, "the same in the two others");

    // A window with see-through parts shows the background through them.
    ScreencopyImage glass = picture;

    glass.rgba[((50U * 100U) + 50U) * 4U + 3U] = 0;
    const ScreencopyImage behind =
        applyFrame(glass, {.shape = {}, .background = PlainBackground{kWhite}, .space = 5, .corner = 0, .shadow = {}});
    check(at(behind, 55, 55)[0] == 255 && at(behind, 55, 55)[3] == 255, "the background shows through a hole");
  }

  void testBroken() {
    check(applyFrame({}, {}).rgba.empty(), "an empty picture");
    check(
        applyFrame({.width = 10, .height = 10, .yInvert = false, .rgba = {1, 2, 3}}, {}).rgba.empty(), "too few bytes"
    );
    const ScreencopyImage tiny = applyFrame(
        numbered(1, 1),
        {.shape = FrameShape::Square,
         .background = {},
         .space = 2,
         .corner = 99,
         .shadow = FrameShadow{.color = kBlack, .blur = 0, .down = 0}}
    );
    check(tiny.width == 5 && tiny.height == 5, "one pixel with corners larger than itself");
  }

  void testSpeed() {
    const ScreencopyImage picture = numbered(3840, 2160);
    const auto start = std::chrono::steady_clock::now();
    const ScreencopyImage out = applyFrame(
        picture,
        {.shape = FrameShape::FourThree,
         .background = BlendBackground{kBlack, kWhite},
         .space = 200,
         .corner = 40,
         .shadow = FrameShadow{.color = kBlack, .blur = 80, .down = 30}}
    );
    std::println(
        "4K in a frame of {}x{}: {} ms", out.width, out.height,
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()
    );
  }

} // namespace

int main() {
  testLayout();
  testPicture();
  testBackgrounds();
  testBroken();
  testSpeed();
  if (g_failures == 0) {
    std::println("annotation frame: all passed");
  }
  return g_failures == 0 ? 0 : 1;
}
