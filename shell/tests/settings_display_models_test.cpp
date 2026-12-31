#include "shell/settings/settings_display_models.h"
#include "tests/test_main.h"

#include <print>
#include <string_view>

namespace {

  using settings::DisplayModelArt;
  using settings::DisplayModelScreen;
  using settings::DisplayModelSpec;

  int g_failures = 0;

  void expectTrue(const char* what, bool cond) {
    if (!cond) {
      std::println(stderr, "settings_display_models_test: FAIL: {}", what);
      ++g_failures;
    }
  }

  bool has(const DisplayModelArt& art, std::string_view part) { return art.svg.find(part) != std::string::npos; }

  bool sameBounds(const DisplayModelArt& a, const DisplayModelArt& b) {
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
  }

  bool contains(const DisplayModelArt& art, const DisplayModelSpec& s) {
    return art.x <= s.x && art.y <= s.y && art.x + art.w >= s.x + s.w && art.y + art.h >= s.y + s.h;
  }

  DisplayModelSpec model(bool laptop, float w, float h) {
    return {
        .laptop = laptop,
        .x = 200.0F,
        .y = 60.0F,
        .w = w,
        .h = h,
        .ringOffset = 3.0F,
        .ringWidth = 2.0F,
        .accent = rgbHex(0x6E8CFF),
        .stand = rgbHex(0x808080)
    };
  }

} // namespace

TEST_MAIN(settings_display_models) {
  for (const bool laptop : {false, true}) {
    for (const auto& [w, h] : {std::pair{140.0F, 80.0F}, std::pair{48.0F, 30.0F}, std::pair{50.0F, 96.0F}}) {
      const DisplayModelSpec rest = model(laptop, w, h);
      const DisplayModelArt base = settings::displayModelArt(rest);
      expectTrue("The face is inside the model's bounds", contains(base, rest));
      expectTrue("The model is one SVG document", base.svg.starts_with("<svg ") && base.svg.ends_with("</svg>"));

      // The image is sized once per tile, so hover and selection must not move the bounds.
      DisplayModelSpec selected = rest;
      selected.selected = true;
      DisplayModelSpec hovered = rest;
      hovered.hovered = true;
      expectTrue("Selecting keeps the bounds", sameBounds(base, settings::displayModelArt(selected)));
      expectTrue("Hovering keeps the bounds", sameBounds(base, settings::displayModelArt(hovered)));

      expectTrue("A model at rest has no ring", !has(base, "stroke-opacity=\"1\"") && !has(base, "stroke-opacity=\"0.45\""));
      expectTrue("A selected model has a solid ring", has(settings::displayModelArt(selected), "stroke-opacity=\"1\""));
      expectTrue("A hovered model has a faint ring", has(settings::displayModelArt(hovered), "stroke-opacity=\"0.45\""));
      expectTrue("The stand is inside the bounds", base.y + base.h >= rest.y + rest.h + settings::kDisplayModelStand);
    }
  }

  // A laptop with its lid shut: no frame, and the screen's place is an outline.
  DisplayModelSpec shutSpec = model(true, 140.0F, 88.0F);
  shutSpec.screen = DisplayModelScreen::Closed;
  const DisplayModelArt shut = settings::displayModelArt(shutSpec);
  expectTrue("An open laptop shows its screen", has(settings::displayModelArt(model(true, 140.0F, 88.0F)), "#16171a"));
  expectTrue("A shut laptop shows no screen", !has(shut, "#16171a"));
  expectTrue("A shut laptop outlines the screen's place", has(shut, "stroke-dasharray"));
  expectTrue("A shut laptop keeps its tile in the bounds", contains(shut, shutSpec));

  // Closed means nothing to a monitor: it draws as a dark screen.
  DisplayModelSpec monitorOff = model(false, 140.0F, 80.0F);
  monitorOff.screen = DisplayModelScreen::Closed;
  expectTrue("A monitor never shuts", has(settings::displayModelArt(monitorOff), "#16171a"));

  DisplayModelSpec mirroring = model(false, 140.0F, 80.0F);
  mirroring.screen = DisplayModelScreen::Striped;
  expectTrue("A mirroring display is striped", has(settings::displayModelArt(mirroring), "url(#stripes)"));

  if (g_failures != 0) {
    std::println(stderr, "settings_display_models_test: {} failure(s)", g_failures);
    return 1;
  }
  return 0;
}
