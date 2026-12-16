#include "shell/settings/settings_display_models.h"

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
    return {.laptop = laptop, .x = 200.0F, .y = 60.0F, .w = w, .h = h, .vpX = 320.0F, .vpY = -80.0F,
            .ringOffset = 3.0F, .ringWidth = 2.0F, .accent = rgbHex(0x6E8CFF)};
  }

} // namespace

int main() {
  for (const bool laptop : {false, true}) {
    for (const auto& [w, h] : {std::pair{140.0F, 80.0F}, std::pair{48.0F, 30.0F}, std::pair{50.0F, 96.0F}}) {
      const DisplayModelSpec rest = model(laptop, w, h);
      const DisplayModelArt base = settings::displayModelArt(rest);
      expectTrue("The face is inside the model's bounds", contains(base, rest));
      expectTrue("The model is one SVG document", base.svg.starts_with("<svg ") && base.svg.ends_with("</svg>"));

      // The image is sized once per tile, so hover, lift and selection must not move the bounds.
      DisplayModelSpec selected = rest;
      selected.selected = true;
      DisplayModelSpec hovered = rest;
      hovered.hovered = true;
      hovered.lift = 1.5F;
      DisplayModelSpec dragged = rest;
      dragged.selected = true;
      dragged.lift = settings::kDisplayModelMaxLift * 3.0F;
      expectTrue("Selecting keeps the bounds", sameBounds(base, settings::displayModelArt(selected)));
      expectTrue("Hovering keeps the bounds", sameBounds(base, settings::displayModelArt(hovered)));
      expectTrue("Lifting keeps the bounds", sameBounds(base, settings::displayModelArt(dragged)));

      expectTrue("A model at rest is not raised", !has(base, "translate("));
      expectTrue("A model at rest has no ring", !has(base, "stroke-opacity=\"1\"") && !has(base, "stroke-opacity=\"0.45\""));
      expectTrue("A selected model has a solid ring", has(settings::displayModelArt(selected), "stroke-opacity=\"1\""));
      expectTrue("A hovered model has a faint ring", has(settings::displayModelArt(hovered), "stroke-opacity=\"0.45\""));
      expectTrue("A hovered model is raised", has(settings::displayModelArt(hovered), "translate(0 -1.5)"));
      expectTrue("A lift is capped", has(settings::displayModelArt(dragged), "translate(0 -4.0)"));
      expectTrue("Only a selected model pools the accent", has(settings::displayModelArt(selected), "url(#pool)")
                                                               && !has(base, "url(#pool)"));
    }
  }

  // A monitor stands on a neck and a plate; a laptop has a deck with keys when there is room for them.
  const DisplayModelArt monitor = settings::displayModelArt(model(false, 140.0F, 80.0F));
  expectTrue("A monitor has a stand", has(monitor, "url(#neck)") && has(monitor, "url(#base)"));
  expectTrue("A monitor has no deck", !has(monitor, "url(#deck)"));
  const DisplayModelArt laptop = settings::displayModelArt(model(true, 140.0F, 88.0F));
  expectTrue("A laptop has a deck", has(laptop, "url(#deck)") && !has(laptop, "url(#neck)"));
  expectTrue("A large laptop shows key caps", has(laptop, "fill=\"#eef0f4\""));
  expectTrue("A lit screen glows", has(laptop, "url(#lit)"));

  // A laptop with its lid shut: the lid lies on the deck and the screen's place is an outline.
  DisplayModelSpec shutSpec = model(true, 140.0F, 88.0F);
  shutSpec.screen = DisplayModelScreen::Closed;
  const DisplayModelArt shut = settings::displayModelArt(shutSpec);
  expectTrue("A shut laptop shows its lid", has(shut, "url(#lid)"));
  expectTrue("A shut laptop shows no screen", !has(shut, "url(#lit)") && !has(shut, "url(#bezel)"));
  expectTrue("A shut laptop outlines the screen's place", has(shut, "stroke-dasharray"));
  expectTrue("A shut laptop keeps its tile in the bounds", contains(shut, shutSpec));

  // Closed means nothing to a monitor: it draws as a dark screen.
  DisplayModelSpec monitorOff = model(false, 140.0F, 80.0F);
  monitorOff.screen = DisplayModelScreen::Closed;
  const DisplayModelArt dark = settings::displayModelArt(monitorOff);
  expectTrue("A monitor never shuts", has(dark, "url(#dark)") && !has(dark, "url(#lid)"));

  DisplayModelSpec mirroring = model(false, 140.0F, 80.0F);
  mirroring.screen = DisplayModelScreen::Striped;
  expectTrue("A mirroring display is striped", has(settings::displayModelArt(mirroring), "url(#stripes)"));

  if (g_failures != 0) {
    std::println(stderr, "settings_display_models_test: {} failure(s)", g_failures);
    return 1;
  }
  return 0;
}
