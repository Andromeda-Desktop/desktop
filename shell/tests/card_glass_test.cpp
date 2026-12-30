#include "shell/desktop/cards/card_color.h"
#include "shell/desktop/cards/card_glass.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/contrast.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace {

  using desktop_cards::CardGround;
  using desktop_cards::CardInk;
  using desktop_cards::kAmber;
  using desktop_cards::white;

  const std::vector<CardInk> kCard{{.ink = white(0.72F)}, {.ink = kAmber}};
  const std::vector<CardInk> kNotice{
      {.ink = white(1.0F)}, {.ink = white(0.88F)}, {.ink = white(1.0F), .fill = white(0.18F)}
  };

  // The contrast of an ink over `backdrop` under `dim` of black, as the GPU blends it.
  double contrast(const CardInk& ink, const Color& backdrop, float dim) {
    const Color dimmed = lerpColor(backdrop, Color{0.0F, 0.0F, 0.0F, 1.0F}, dim);
    const Color behind = lerpColor(dimmed, Color{ink.fill.r, ink.fill.g, ink.fill.b, 1.0F}, ink.fill.a);
    return contrastRatio(lerpColor(behind, Color{ink.ink.r, ink.ink.g, ink.ink.b, 1.0F}, ink.ink.a), behind);
  }

  void everyGreyHoldsAndDarkTakesNothing() {
    for (const std::vector<CardInk>& inks : {kCard, kNotice}) {
      float last = 0.0F;
      for (int i = 0; i <= 255; ++i) {
        const float grey = static_cast<float>(i) / 255.0F;
        const Color backdrop{grey, grey, grey, 1.0F};
        const float dim = desktop_cards::cardDim(backdrop, inks);
        for (const CardInk& ink : inks) {
          TEST_CHECK(contrast(ink, backdrop, dim) >= 4.5);
        }
        TEST_CHECK(dim >= last);
        TEST_CHECK(grey > 0.2F || dim == 0.0F);
        last = dim;
      }
      TEST_CHECK(last > 0.0F);
    }
  }

  void everyColourThroughTheGlassHolds() {
    const glass::Range range = glass::recipe(glass::Role::Module, {}).white;
    for (int r = 0; r <= 8; ++r) {
      for (int g = 0; g <= 8; ++g) {
        for (int b = 0; b <= 8; ++b) {
          const std::array<float, 3> shown = glass::face(
              range, glass::Ink::White,
              {static_cast<float>(r) / 8.0F, static_cast<float>(g) / 8.0F, static_cast<float>(b) / 8.0F}
          );
          const Color backdrop{shown[0], shown[1], shown[2], 1.0F};
          const float dim = desktop_cards::cardDim(backdrop, kCard);
          for (const CardInk& ink : kCard) {
            TEST_CHECK(contrast(ink, backdrop, dim) >= 4.5);
          }
        }
      }
    }
  }

  void pastInkRisesBeforeTheLayer() {
    const Color dark{0.1F, 0.1F, 0.1F, 1.0F};
    TEST_CHECK(desktop_cards::cardInkAlpha(0.62F, dark, desktop_cards::cardDim(dark, kCard)) == 0.62F);
    const float top = glass::tone(glass::recipe(glass::Role::Module, {}).white, glass::Ink::White, 1.0F);
    const Color bright{top, top, top, 1.0F};
    const float dim = desktop_cards::cardDim(bright, kCard);
    const float past = desktop_cards::cardInkAlpha(0.62F, bright, dim);
    TEST_CHECK(past > 0.62F && past <= 0.72F);
    TEST_CHECK(contrast({.ink = white(past)}, bright, dim) >= 4.5);
  }

  // A 20 x 10 picture of `dark`, with the first `bright` cells of its left half white.
  LumaGrid picture(int bright, std::uint8_t dark = 20) {
    LumaGrid grid{.columns = 20, .rows = 10, .cells = std::vector<std::uint8_t>(200, dark)};
    for (int i = 0; i < bright; ++i) {
      grid.cells[static_cast<std::size_t>(i / 10 * 20 + i % 10)] = 255;
    }
    return grid;
  }

  void theBrightestTenthUnderTheCardCounts() {
    const CardGround glassGround{.glass = glass::recipe(glass::Role::Module, {}).white};
    const AuthRect left{0.0F, 0.0F, 100.0F, 100.0F};
    const AuthRect right{100.0F, 0.0F, 100.0F, 100.0F};
    const auto at = [&](const LumaGrid& grid, const AuthRect& area) {
      return desktop_cards::cardBackdrop(grid, area, 200.0F, 100.0F, glassGround)->r;
    };
    TEST_CHECK(at(picture(30), left) > 0.5F);
    TEST_CHECK(at(picture(5), left) < 0.2F);
    TEST_CHECK(at(picture(30), right) < 0.2F);
    TEST_CHECK(!desktop_cards::cardBackdrop({}, left, 200.0F, 100.0F, glassGround).has_value());
    // A card that paints its own ground hides the picture as far as that ground covers it.
    const CardGround own{.fill = {0.1F, 0.1F, 0.1F, 1.0F}};
    TEST_CHECK(desktop_cards::cardBackdrop(picture(100), left, 200.0F, 100.0F, own)->r < 0.11F);
  }

  void aColouredPictureKeepsItsHue() {
    LumaGrid sky{.columns = 1, .rows = 1, .cells = {120}, .colours = {{51, 115, 191}}};
    const CardGround glassGround{.glass = glass::recipe(glass::Role::Module, {}).white};
    const Color backdrop = *desktop_cards::cardBackdrop(sky, {0.0F, 0.0F, 10.0F, 10.0F}, 10.0F, 10.0F, glassGround);
    TEST_CHECK(backdrop.b > backdrop.g && backdrop.g > backdrop.r);
  }

} // namespace

TEST_MAIN(card_glass) {
  everyGreyHoldsAndDarkTakesNothing();
  everyColourThroughTheGlassHolds();
  pastInkRisesBeforeTheLayer();
  theBrightestTenthUnderTheCardCounts();
  aColouredPictureKeepsItsHue();
  return 0;
}
