// The looks of the editor's clock on both of its sides, those that the user keeps, and the inks of a picture.
#include "i18n/i18n.h"
#include "lockscreen/lockscreen_settings.h"
#include "render/core/color.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/clock_style.h"
#include "shell/desktop/clock_model.h"
#include "shell/editor/clock_samples.h"
#include "shell/editor/look_shelf.h"
#include "shell/editor/picture_colours.h"
#include "shell/editor/screen_look.h"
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

  editor::ScreenLook lockLook() {
    LockscreenConfig lock;
    lock.clockStyle = "flex";
    lock.clockWeight = 640;
    lock.clockPlace = "300,250";
    lock.clockStacked = true;
    lock.clockDepth = false;
    lock.widgets = {"weather", "battery"};
    return editor::lockScreenLook(
        lock, "/a \"b\"\n.png",
        {{.id = "a", .type = "weather", .outputName = "DP-1", .spot = FreeSpot{0.25F, 0.5F, 170.0F, 120.0F}},
         {.id = "b", .type = "notes", .settings = {{"show_locked", true}}, .spot = FreeSpot{0.75F, 0.5F, 200.0F, 200.0F}}}
    );
  }

  void testAScreenComesBackFromItsText() {
    const editor::ScreenLook lock = lockLook();
    const auto back = editor::lookFrom(editor::textOf(lock));
    TEST_CHECK(back.has_value() && *back == lock);
    const editor::ScreenLook desktop = editor::desktopLook(
        std::nullopt, {{.id = "c", .type = "clock", .settings = {{"face", std::string("serif")}}, .spot = FreeSpot{}}}
    );
    const auto desktopBack = editor::lookFrom(editor::textOf(desktop));
    TEST_CHECK(desktopBack.has_value() && *desktopBack == desktop);
    // One kept before looks held the screen changes the clock alone.
    const auto old = editor::lookFrom("flex;640;88;40;0;tint;25;#ffcc88;178");
    TEST_CHECK(old.has_value() && old->holds == editor::ScreenLook::Holds::Clock);
    LockscreenConfig config;
    config.layout = "split";
    config.clockPlace = "100,100";
    editor::wear(*old, config);
    TEST_CHECK(config.layout == "split" && config.clockPlace == "100,100" && config.clockWeight == 640);
    std::string newer = editor::textOf(lock);
    newer.replace(newer.find("version = 1"), 11, "version = 9");
    for (const std::string& bad : {std::string(), std::string("x = ["), std::string("version = 1"), newer}) {
      TEST_CHECK(!editor::lookFrom(bad).has_value());
    }
  }

  void testAScreenIsWornWhole() {
    const editor::ScreenLook look = lockLook();
    LockscreenConfig config;
    config.theme = "ryoku";
    editor::wear(look, config);
    TEST_CHECK(editor::sameScreen(
        editor::lockScreenLook(config, look.picture, editor::widgetsOf(look, "DP-2")), look
    ));
    TEST_CHECK(editor::widgetsOf(look, "DP-2").front().outputName == "DP-2");
    TEST_CHECK(editor::widgetsOf(look, "DP-2")[0].id != editor::widgetsOf(look, "DP-2")[1].id);
    config.clockPlace = "301,400";
    TEST_CHECK(!editor::sameScreen(editor::lockScreenLook(config, look.picture, look.widgets), look));
  }

  void testALookGoesToTheOtherSide() {
    const editor::ScreenLook desktop = editor::onSide(lockLook(), editor::Side::Desktop);
    TEST_CHECK(desktop.widgets.size() == 3 && desktop.widgets.front().type == "clock");
    TEST_CHECK(std::get<FreeSpot>(desktop.widgets.front().spot).x == 0.3F);
    const editor::ScreenLook back = editor::onSide(desktop, editor::Side::LockScreen);
    TEST_CHECK(back.place == "300,250" && back.stacked && !back.depth && back.widgets.size() == 2);
    // What the user did not allow on a locked screen does not get there by a look.
    editor::ScreenLook hidden = desktop;
    hidden.widgets.back().settings.clear();
    TEST_CHECK(editor::onSide(hidden, editor::Side::LockScreen).widgets.size() == 1);
  }

  void testTheScreenBeforeTheLooksStays() {
    const editor::ScreenLook own = lockLook();
    const std::string picture = *own.picture;
    editor::LookShelf::From from{.side = editor::Side::LockScreen, .screen = {1920.0F, 1080.0F}};
    editor::LookShelf shelf;
    shelf.show(from);
    TEST_CHECK(shelf.looks().size() == editor::looks().size());
    TEST_CHECK(shelf.worn(own, picture) < 0);

    const auto wornOver = [&](const editor::ScreenLook& now, std::size_t index) {
      from.before = shelf.beforeWith(now, picture);
      LockscreenConfig config;
      editor::wear(shelf.looks()[index].look, config);
      const editor::ScreenLook put =
          editor::lockScreenLook(config, now.picture, editor::widgetsOf(shelf.looks()[index].look, "DP-1"));
      shelf.show(from);
      return put;
    };
    const editor::ScreenLook first = wornOver(own, 0);
    TEST_CHECK(shelf.looks().front().kind == editor::LookShelf::Kind::Before && shelf.worn(first, picture) == 1);
    // From look to look it is still the user's own screen.
    const editor::ScreenLook second = wornOver(first, 2);
    TEST_CHECK(editor::lookFrom(from.before) == own);
    const editor::ScreenLook back = wornOver(second, 0);
    TEST_CHECK(editor::sameScreen(back, own) && shelf.worn(back, picture) == 0);
    // A change by hand makes the changed screen the one to come back to.
    editor::ScreenLook changed = second;
    changed.place = "111,222";
    TEST_CHECK(editor::lookFrom(shelf.beforeWith(changed, picture)) == changed);

    // One that was kept is named before the same screen as it was.
    from.kept = {"broken", editor::textOf(own)};
    shelf.show(from);
    const int kept = shelf.worn(own, picture);
    TEST_CHECK(kept == 1 && shelf.looks()[1].kind == editor::LookShelf::Kind::Kept && shelf.looks()[1].index == 1);
  }

  void testReadyScreensFitTheirScreen() {
    const PictureColours inks = editor::pictureColours({});
    const auto check = [&](float width, float height) {
      std::size_t placed = 0;
      for (std::size_t i = 0; i < editor::looks().size(); ++i) {
        const editor::ScreenLook look = editor::readyLook(i, inks, {width, height});
        TEST_CHECK(!look.picture.has_value() && clockPlaceFor(look.place).has_value());
        TEST_CHECK(editor::lookFrom(editor::textOf(look)) == look);
        TEST_CHECK(editor::sameScreen(
            editor::onSide(look, editor::Side::LockScreen), editor::onSide(look, editor::Side::LockScreen)
        ));
        TEST_CHECK(editor::onSide(editor::onSide(look, editor::Side::Desktop), editor::Side::LockScreen).widgets.size()
                   == look.widgets.size());
        float right = 0.0F;
        for (const GridWidgetState& widget : look.widgets) {
          const auto& spot = std::get<FreeSpot>(widget.spot);
          TEST_CHECK(spot.x * width - spot.width * 0.5F >= right);
          right = spot.x * width + spot.width * 0.5F;
          TEST_CHECK(right <= width && spot.y * height + spot.height * 0.5F < height * 0.75F);
          ++placed;
        }
      }
      return placed;
    };
    TEST_CHECK(check(1920.0F, 1080.0F) == 7);
    TEST_CHECK(check(1280.0F, 720.0F) == 7);
    TEST_CHECK(check(320.0F, 480.0F) == 0);
  }

} // namespace

TEST_MAIN(editor_looks) {
  i18n::Service::instance().init("en");
  testInksComeFromThePicture();
  testAKeptLookComesBack();
  testReadyLooksWorkOnBothSides();
  testAScreenComesBackFromItsText();
  testAScreenIsWornWhole();
  testALookGoesToTheOtherSide();
  testReadyScreensFitTheirScreen();
  testTheScreenBeforeTheLooksStays();
  testSizesAreNamedOrNumbers();
  testEveryFontHasASample();
  return 0;
}
