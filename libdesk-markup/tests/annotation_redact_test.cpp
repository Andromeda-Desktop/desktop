// The blur mark is the same whatever it hides, and its edges and speed are
// right.
#include "markup/annotation_redact.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <functional>
#include <print>
#include <span>
#include <string>
#include <vector>

using namespace markup;

namespace {

  int g_failures = 0;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      std::println(stderr, "FAIL {}", what);
    }
  }

  struct Canvas {
    int width;
    int height;
    std::vector<std::uint32_t> pixels;
    Canvas(int w, int h, std::uint32_t color)
        : width(w), height(h), pixels(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), color) {}
    void fill(int x, int y, int w, int h, std::uint32_t color) {
      for (int row = y; row < y + h; ++row) {
        std::fill_n(
            pixels.begin() + (static_cast<std::ptrdiff_t>(row) * width) + x, static_cast<std::ptrdiff_t>(w), color
        );
      }
    }
    [[nodiscard]] ArgbView view() const {
      return {.pixels = pixels.data(), .width = width, .height = height, .stride = width};
    }
  };

  // Digits of 5 x 7 blocks, a row in five bits.
  constexpr std::array<std::array<int, 7>, 10> kDigits{{
      {14, 17, 19, 21, 25, 17, 14},
      {4, 12, 4, 4, 4, 4, 14},
      {14, 17, 1, 2, 4, 8, 31},
      {31, 2, 4, 2, 1, 17, 14},
      {2, 6, 10, 18, 31, 2, 2},
      {31, 16, 30, 1, 1, 17, 14},
      {6, 8, 16, 30, 17, 17, 14},
      {31, 1, 2, 4, 8, 8, 8},
      {14, 17, 17, 14, 17, 17, 14},
      {14, 17, 17, 15, 1, 2, 12},
  }};

  Canvas withNumber(const std::string& number, int block, std::uint32_t ink, std::uint32_t paper) {
    Canvas canvas(400, 100, paper);
    for (std::size_t i = 0; i < number.size(); ++i) {
      const auto& digit = kDigits[static_cast<std::size_t>(number[i] - '0')];
      for (int row = 0; row < 7; ++row) {
        for (int column = 0; column < 5; ++column) {
          if (((digit[static_cast<std::size_t>(row)] >> (4 - column)) & 1) != 0) {
            canvas.fill(
                40 + (static_cast<int>(i) * 6 * block) + (column * block), 30 + (row * block), block, block, ink
            );
          }
        }
      }
    }
    return canvas;
  }

  constexpr PixelRect kAll{.x = 0, .y = 0, .width = 10000, .height = 10000};

  // Whoever has the font, the place and the seed can try every code. All of them
  // must give this very blur.
  void testCodesStayHidden() {
    struct Look {
      std::uint32_t ink, paper;
      int block;
    };
    for (const Look& look :
         {Look{0xFF000000, 0xFFFFFFFF, 2}, Look{0xFF000000, 0xFFFFFFFF, 4}, Look{0xFFE6E6E6, 0xFF1E1E22, 3}}) {
      const PixelRect part{.x = 38, .y = 28, .width = (4 * 6 * look.block) + 4, .height = (7 * look.block) + 4};
      const auto blurOf = [&](const std::string& code) {
        return redact(withNumber(code, look.block, look.ink, look.paper).view(), part, 14, 96, 1, kAll).pixels;
      };
      const auto first = blurOf("0000");
      int different = 0;
      for (int code = 1; code < 10000; code += 7) {
        different += blurOf(std::format("{:04}", code)) != first ? 1 : 0;
      }
      check(different == 0, std::format("{} codes show through the blur", different));
    }
  }

  // Two marks over one code: neither may show what the other hides, and nor may
  // one show what the crop took away.
  void testNeighborsStayHidden() {
    const PixelRect left{.x = 36, .y = 26, .width = 48, .height = 36};
    const PixelRect right{.x = 84, .y = 26, .width = 60, .height = 36};
    const std::array covered{left, right};
    const PixelRect shown{.x = 0, .y = 0, .width = 84, .height = 100};
    const Canvas one = withNumber("1111", 4, 0xFF000000, 0xFFFFFFFF);
    const Canvas other = withNumber("1188", 4, 0xFF000000, 0xFFFFFFFF);
    const auto blurOf = [&](const Canvas& canvas, PixelRect visible, std::span<const PixelRect> others) {
      return redact(canvas.view(), left, 14, 96, 1, visible, others).pixels;
    };
    check(blurOf(one, kAll, {}) != blurOf(other, kAll, {}), "the test sees a difference beside the mark");
    check(blurOf(one, kAll, covered) == blurOf(other, kAll, covered), "a mark shows nothing of its neighbor");
    check(blurOf(one, shown, {}) == blurOf(other, shown, {}), "a mark shows nothing of what the crop removes");
  }

  void testShape() {
    Canvas canvas(300, 200, 0xFF3366CC);
    canvas.fill(150, 0, 150, 200, 0xFFFFFFFF);
    const Redaction out = redact(canvas.view(), {.x = 20, .y = 10, .width = 201, .height = 99}, 16, 60, 3, kAll);
    check(out.step >= 1 && out.width * out.step >= 201 && out.height * out.step >= 99, "it covers the whole part");
    check(out.pixels.size() == static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height), "its size");
    check(
        std::ranges::all_of(out.pixels, [](std::uint32_t p) { return p >> 24U == 255; }), "it hides all that is below"
    );
    const auto red = [&](int x) { return static_cast<int>((out.pixels[static_cast<std::size_t>(x)] >> 16U) & 0xFFU); };
    check(red(0) < 110 && red(out.width - 1) > 180, "the colors around it go on");
    check(
        redact(canvas.view(), {.x = 20, .y = 10, .width = 201, .height = 99}, 16, 60, 3, kAll).pixels == out.pixels,
        "the same each time"
    );
    check(
        redact(canvas.view(), {.x = 20, .y = 10, .width = 201, .height = 99}, 16, 60, 4, kAll).pixels != out.pixels,
        "another seed, another look"
    );

    Canvas even(100, 100, 0xFFFFFFFF);
    const Redaction plain = redact(even.view(), {.x = 0, .y = 0, .width = 100, .height = 100}, 10, 60, 3, kAll);
    check(
        std::ranges::adjacent_find(plain.pixels, std::not_equal_to{}) != plain.pixels.end(),
        "an even part shows that it is covered"
    );

    // Premultiplied glass: no channel may pass the alpha.
    Canvas glass(100, 100, 0x40102030);
    for (const std::uint32_t p :
         redact(glass.view(), {.x = 0, .y = 0, .width = 100, .height = 100}, 10, 60, 3, kAll).pixels) {
      const std::uint32_t a = p >> 24U;
      check(
          (p & 0xFFU) <= a && ((p >> 8U) & 0xFFU) <= a && ((p >> 16U) & 0xFFU) <= a, "a see-through part stays valid"
      );
    }
  }

  void testEdges() {
    const Canvas canvas(50, 40, 0xFF808080);
    for (const PixelRect& part :
         {PixelRect{-30, -30, 40, 40}, {45, 35, 400, 300}, {-10, -10, 70, 60}, {10, 10, 1, 1}, {0, 39, 50, 1}}) {
      check(!redact(canvas.view(), part, 14, 96, 1, kAll).pixels.empty(), "a part over the edge");
    }
    for (const PixelRect& part : {PixelRect{50, 0, 10, 10}, {-10, 0, 10, 10}, {0, 0, 0, 10}, {0, 0, 10, -4}}) {
      check(redact(canvas.view(), part, 14, 96, 1, kAll).pixels.empty(), "nothing outside the picture");
    }
    check(redact({}, {0, 0, 10, 10}, 14, 96, 1, kAll).pixels.empty(), "no picture");
  }

  void testSpeed() {
    const Canvas canvas(3840, 2160, 0xFF405060);
    const auto start = std::chrono::steady_clock::now();
    const Redaction out = redact(canvas.view(), {.x = 0, .y = 0, .width = 3840, .height = 2160}, 28, 192, 1, kAll);
    const auto took = std::chrono::steady_clock::now() - start;
    std::println("all of a 4K picture: {} ms", std::chrono::duration_cast<std::chrono::milliseconds>(took).count());
    check(!out.pixels.empty(), "a whole 4K picture");
  }

} // namespace

int main() {
  testCodesStayHidden();
  testNeighborsStayHidden();
  testShape();
  testEdges();
  testSpeed();
  if (g_failures == 0) {
    std::println("annotation redact: all passed");
  }
  return g_failures == 0 ? 0 : 1;
}
