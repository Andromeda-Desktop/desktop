// The looks of the editor's clock on both of its sides, those that the user keeps, and the inks of a picture.
#include "i18n/i18n.h"
#include "lockscreen/lockscreen_settings.h"
#include "render/core/color.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/clock_style.h"
#include "shell/desktop/clock_model.h"
#include "shell/editor/clock_samples.h"
#include "shell/editor/picture_colours.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "tokens/desktop_clock.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace {

  using editor::ClockLook;
  using editor::PictureColours;

  std::vector<std::uint8_t> pixels(std::initializer_list<std::pair<std::array<std::uint8_t, 3>, int>> parts) {
    std::vector<std::uint8_t> rgba;
    for (const auto& [rgb, count] : parts) {
      for (int i = 0; i < count; ++i) {
        rgba.insert(rgba.end(), {rgb[0], rgb[1], rgb[2], 255});
      }
    }
    return rgba;
  }

  float luminance(const Color& c) { return 0.2126F * c.r + 0.7152F * c.g + 0.0722F * c.b; }

  void testInksComeFromThePicture() {
    // A red roof before a blue sky.
    const PictureColours inks = editor::pictureColours(pixels({{{30, 90, 200}, 700}, {{200, 60, 40}, 300}}));
    TEST_CHECK(inks[0].r == 1.0F && inks[0].g == 1.0F && inks[0].b == 1.0F);
    TEST_CHECK(std::ranges::any_of(inks, [](const Color& c) { return c.b > c.r + 0.2F; }));
    TEST_CHECK(std::ranges::any_of(inks, [](const Color& c) { return c.r > c.b + 0.2F; }));
    // The light tints read on a dark picture, and the last one on a light picture.
    TEST_CHECK(luminance(inks[1]) > 0.7F && luminance(inks[2]) > 0.7F && luminance(inks[5]) < 0.2F);
    for (const Color& ink : inks) {
      TEST_CHECK(ink.r >= 0.0F && ink.r <= 1.0F && ink.g >= 0.0F && ink.g <= 1.0F && ink.b >= 0.0F && ink.b <= 1.0F);
    }
    // A grey one and none at all give greys, all of them inks to choose from.
    for (const auto& picture : {pixels({{{120, 120, 120}, 50}}), std::vector<std::uint8_t>{}}) {
      const PictureColours plain = editor::pictureColours(picture);
      for (const Color& ink : plain) {
        TEST_CHECK(std::max({ink.r, ink.g, ink.b}) - std::min({ink.r, ink.g, ink.b}) < 0.2F);
      }
      TEST_CHECK(editor::colourText(plain[3]) != editor::colourText(plain[4]));
    }
  }

  void testAKeptLookComesBack() {
    LockscreenConfig lock;
    lock.clockStyle = "flex";
    lock.clockWeight = 640;
    lock.clockWidth = 88;
    lock.clockRound = 40;
    lock.clockMaterial = "tint";
    lock.clockFrost = 25;
    lock.clockColor = "#ffcc88";
    lock.clockSize = "178";
    const ClockLook look = editor::lookOf(lock);
    TEST_CHECK(editor::keptLook(editor::keptText(look)) == look);
    LockscreenConfig other;
    editor::apply(look, other);
    TEST_CHECK(editor::lookOf(other) == look);
    // Text that a hand or another version wrote.
    for (const char* bad :
         {"", "flex", "flex;640;88;40;0;tint;25;#ffcc88", "nosuch;640;88;40;0;tint;25;#ffcc88;178",
          "flex;x;88;40;0;tint;25;#ffcc88;178", "flex;640;88;40;0;wood;25;#ffcc88;178",
          "flex;640;88;40;0;tint;25;pinkish;178", "flex;640;88;40;0;tint;25;#ffcc88;huge"}) {
      TEST_CHECK(!editor::keptLook(bad).has_value());
    }
  }

  void testReadyLooksWorkOnBothSides() {
    const PictureColours inks = editor::pictureColours(pixels({{{30, 90, 200}, 700}, {{200, 60, 40}, 300}}));
    const Color white{1.0F, 1.0F, 1.0F, 1.0F};
    TEST_CHECK(editor::looks().size() == 6);
    for (const editor::Look& ready : editor::looks()) {
      const ClockLook look = editor::lookFor(ready, inks);
      TEST_CHECK(clockStyleById(look.style).id == look.style);
      TEST_CHECK(editor::keptLook(editor::keptText(look)) == look);
      const editor::LookTile tile = editor::lookTile("name", look, white, white, white);
      TEST_CHECK(!tile.clock.lines.empty() && tile.size > 0.0F && tile.top + tile.size <= 1.0F);

      const desktop_clock::Settings desktop =
          desktop_clock::settingsFrom(editor::settingsOf(look, {{"date", false}, {"stacked", true}}));
      TEST_CHECK(!desktop.date && desktop.stacked);
      TEST_CHECK(desktop.size >= Tokens::componentDesktopClockSizeMin);
      TEST_CHECK(desktop.size <= Tokens::componentDesktopClockSizeMax);
      TEST_CHECK(look.colour == "white" ? desktop.colour.empty() : desktop.colour == look.colour);
      // There and back it is the same clock as far as the desktop can show it.
      const ClockLook back = editor::lookOf(desktop);
      TEST_CHECK(back.material == look.material && back.colour == look.colour);
      TEST_CHECK(desktop_clock::settingsFrom(editor::settingsOf(back, {})).face == desktop.face);
    }
  }

  void testSizesAreNamedOrNumbers() {
    TEST_CHECK(clockSizeFor("") == 0.0F);
    TEST_CHECK(clockSizeFor("m") > 0.0F && clockSizeFor("l") > clockSizeFor("m"));
    TEST_CHECK(clockSizeFor("178") == 178.0F);
    TEST_CHECK(clockSizeFor("5") == 0.0F || clockSizeFor("5") >= static_cast<float>(kClockSizeMin));
    TEST_CHECK(clockSizeFor("99999") <= static_cast<float>(kClockSizeMax));
    TEST_CHECK(clockSizeFor("17x") == 0.0F);
  }

  void testEveryFontHasASample() {
    TEST_CHECK(editor::lockCardFonts().size() == 8);
    TEST_CHECK(editor::sampleOf(clockStyleById("devanagari"), {}).lines.front() == "१०:०९");
    for (const editor::CardFont& font : editor::lockCardFonts()) {
      const ClockStyle& style = clockStyleById(font.style);
      TEST_CHECK(style.id == font.style);
      TEST_CHECK(!editor::sampleOf(style, font.axes).family.empty());
      TEST_CHECK(desktop_clock::faceById(font.face).id == font.face);
      TEST_CHECK(editor::cardFontOf(font.style, font.axes) >= 0);
    }
    for (const desktop_clock::Face& face : desktop_clock::faces()) {
      TEST_CHECK(editor::sampleOf(face).lines.size() == 1);
    }
    TEST_CHECK(editor::sampleOf(desktop_clock::faceById("devanagari")).lines.front() == "१०:०९");
  }

} // namespace

TEST_MAIN(editor_looks) {
  i18n::Service::instance().init("en");
  testInksComeFromThePicture();
  testAKeptLookComesBack();
  testReadyLooksWorkOnBothSides();
  testSizesAreNamedOrNumbers();
  testEveryFontHasASample();
  return 0;
}
