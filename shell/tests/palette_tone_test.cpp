#include "render/animation/animation_manager.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "ui/controls/box.h"
#include "ui/palette.h"
#include "wayland/glass_surface.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <print>
#include <random>
#include <string>

namespace {

  bool g_ok = true;

  void expect(bool condition, const std::string& message) {
    if (!condition) {
      std::println(stderr, "palette_tone_test: FAIL: {}", message);
      g_ok = false;
    }
  }

  std::unique_ptr<Box> labelBox(ColorRole role = ColorRole::Label1) {
    auto box = std::make_unique<Box>();
    box->setFill(colorSpecFromRole(role));
    return box;
  }

} // namespace

TEST_MAIN(palette_tone) {
  const Palette light = tokenPalette(true);
  const Palette dark = tokenPalette(false);
  setDarkPalette(dark);
  setPalette(light);
  expect(light.label1 != dark.label1, "light and dark label_1 differ");

  // A selected segment that lets go: over a light page the mix is never darker than the darker of its two ends.
  const Color pane = rgba(1.0F, 1.0F, 1.0F, 1.0F);
  const Color tint = rgba(0.0F, 0.0F, 0.0F, 0.05F);
  const auto overPage = [](const Color& c) { return c.r * c.a + 0.95F * (1.0F - c.a); };
  for (int step = 0; step <= 20; ++step) {
    const float shown = overPage(lerpColor(pane, tint, static_cast<float>(step) / 20.0F));
    expect(shown >= overPage(tint) - 1e-4F && shown <= overPage(pane) + 1e-4F,
           "white that fades to a faint tint stays between the two");
  }
  const Color last = lerpColor(pane, tint, 1.0F);
  expect(lerpColor(pane, tint, 0.0F) == pane && std::abs(last.r - tint.r) < 1e-6F && std::abs(last.a - tint.a) < 1e-6F,
         "a blend ends in its colours");

  Node darkRoot;
  darkRoot.setPaletteTone(PaletteTone::Dark);
  Box* attached = static_cast<Box*>(darkRoot.addChild(labelBox()));
  expect(attached->style().fill == dark.label1, "a box added under a Dark root resolves the dark label_1");

  Node schemeRoot;
  Box* plain = static_cast<Box*>(schemeRoot.addChild(labelBox()));
  expect(plain->style().fill == light.label1, "a box under a Scheme root resolves the scheme label_1");

  schemeRoot.setPaletteTone(PaletteTone::Dark);
  expect(plain->style().fill == dark.label1, "a root that turns Dark re-resolves its children");
  schemeRoot.setPaletteTone(std::nullopt);
  expect(plain->style().fill == light.label1, "a root that drops its tone returns to the scheme");

  setPalette(dark);
  setPalette(light);
  expect(attached->style().fill == dark.label1, "a palette change keeps the Dark subtree dark");

  auto moved = darkRoot.removeChild(attached);
  Box* landed = static_cast<Box*>(schemeRoot.addChild(std::move(moved)));
  expect(landed->style().fill == light.label1, "a box moved from a Dark root to a Scheme root resolves again");
  auto back = schemeRoot.removeChild(landed);
  attached = static_cast<Box*>(darkRoot.addChild(std::move(back)));
  expect(attached->style().fill == dark.label1, "a box moved back under the Dark root resolves the dark label_1");

  Node* kept = darkRoot.addChild(std::make_unique<Node>());
  auto out = darkRoot.removeChild(kept);
  Box* joined = static_cast<Box*>(out->addChild(labelBox()));
  darkRoot.addChild(std::move(out));
  expect(joined->style().fill == dark.label1, "a box added to a subtree while it is out resolves again on its return");

  Node glassRoot;
  Box* ink1 = static_cast<Box*>(glassRoot.addChild(labelBox()));
  Box* ink2 = static_cast<Box*>(glassRoot.addChild(labelBox(ColorRole::Label2)));
  const Color tokenInk2 = ink2->style().fill;
  glassRoot.setInkLift(0.0F);
  expect(ink1->style().fill.a == 1.0F, "label_1 on glass is opaque");
  expect(ink1->style().fill.r == light.label1.r, "label_1 on glass keeps its colour");
  expect(ink2->style().fill.a > tokenInk2.a, "label_2 on glass is denser than its token");
  Box* late = static_cast<Box*>(glassRoot.addChild(labelBox(ColorRole::Label2)));
  expect(late->style().fill == ink2->style().fill, "a label that joins glass later is as dense as one that was there");
  glassRoot.setInkLift(std::nullopt);
  expect(ink1->style().fill == light.label1, "a root that leaves glass returns label_1 to its token");

  // A window glass fill thickens with its root's lift and keeps its alpha off glass.
  ColorSpec windowFill = colorSpecFromRole(ColorRole::SolidRegular, 0.5F);
  windowFill.dense = 0.6F;
  Box* sheet = static_cast<Box*>(glassRoot.addChild(std::make_unique<Box>()));
  sheet->setFill(windowFill);
  const float baseAlpha = sheet->style().fill.a;
  glassRoot.setInkLift(1.0F);
  const float liftedAlpha = sheet->style().fill.a;
  expect(std::abs(liftedAlpha - baseAlpha / 0.5F * glass::denser(0.5F, 1.0F, 0.6F)) < 1e-4F,
         "a dense fill at full lift takes glass::denser of its alpha");
  expect(liftedAlpha > baseAlpha, "a dense fill at full lift is denser than off glass");
  glassRoot.setInkLift(0.0F);
  expect(sheet->style().fill.a == baseAlpha, "a dense fill at zero lift keeps its alpha");
  glassRoot.setInkLift(std::nullopt);
  expect(sheet->style().fill.a == baseAlpha, "a dense fill off glass keeps its alpha");

  // A caller may empty a box of every child, its own background included.
  Box* emptied = static_cast<Box*>(glassRoot.addChild(labelBox()));
  while (!emptied->children().empty()) {
    (void)emptied->removeChild(emptied->children().back().get());
  }
  glassRoot.setInkLift(0.0F);
  const auto* background =
      emptied->children().empty() ? nullptr : dynamic_cast<const RectNode*>(emptied->children().front().get());
  expect(background != nullptr && background->style().fill == emptied->style().fill,
         "an emptied box draws its fill again on the next repaint");
  glassRoot.setInkLift(std::nullopt);

  // Model: random fades, reversals, snaps and ticks. Invariants in every reachable state: the fill lies between the
  // dark and light label_1; a fade or a reversal never jumps the fill; a settled subtree has its tone's exact colour.
  setLightPalette(light);
  AnimationManager animations;
  Node fadeRoot;
  fadeRoot.setAnimationManager(&animations);
  fadeRoot.setPaletteTone(PaletteTone::Light);
  Box* faded = static_cast<Box*>(fadeRoot.addChild(labelBox()));
  const auto between = [&](const Color& c) {
    const auto in = [](float v, float a, float b) { return v >= std::min(a, b) - 1e-4F && v <= std::max(a, b) + 1e-4F; };
    return in(c.r, dark.label1.r, light.label1.r) && in(c.g, dark.label1.g, light.label1.g)
        && in(c.b, dark.label1.b, light.label1.b) && in(c.a, dark.label1.a, light.label1.a);
  };
  const auto distance = [](const Color& a, const Color& b) {
    return std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b), std::abs(a.a - b.a)});
  };
  const desk::motion::SpringConfig spring{.damping = 1.0, .stiffness = 1542.1};
  std::mt19937 random(7);
  auto clock = std::chrono::steady_clock::now();
  const auto advance = [&](int ms) {
    clock += std::chrono::milliseconds(ms);
    animations.tickAt(clock);
  };
  for (int step = 0; step < 4000; ++step) {
    const Color before = faded->style().fill;
    const int event = static_cast<int>(random() % 4);
    if (event == 0 || event == 1) {
      fadeRoot.fadePaletteTone(event == 0 ? PaletteTone::Dark : PaletteTone::Light, spring);
      expect(distance(before, faded->style().fill) < 1e-4F, "a fade or reversal does not jump the colour");
    } else if (event == 2 && random() % 8 == 0) {
      fadeRoot.setPaletteTone(random() % 2 == 0 ? PaletteTone::Dark : PaletteTone::Light);
    } else {
      advance(static_cast<int>(random() % 40));
    }
    expect(between(faded->style().fill), "the fill stays between the dark and light label_1");
    if (!fadeRoot.paletteToneFade().has_value()) {
      const Color& want = fadeRoot.paletteTone() == PaletteTone::Dark ? dark.label1 : light.label1;
      expect(faded->style().fill == want, "a settled subtree has its tone's colour");
    }
    if (!g_ok) {
      std::println(stderr, "palette_tone_test: model failed at step {}", step);
      break;
    }
  }
  for (int i = 0; i < 200 && fadeRoot.paletteToneFade().has_value(); ++i) {
    advance(16);
  }
  expect(!fadeRoot.paletteToneFade().has_value(), "a fade settles");

  Node inkRoot;
  inkRoot.setAnimationManager(&animations);
  Box* onGlass = static_cast<Box*>(inkRoot.addChild(labelBox()));
  GlassInk ink;
  ink.show(inkRoot, glass::Role::Menu);
  expect(inkRoot.paletteTone() == PaletteTone::Light, "menu glass starts in the ink of a light scheme");
  ink.show(inkRoot, glass::Role::Module);
  expect(inkRoot.paletteTone() == PaletteTone::Dark, "module glass starts in white ink in every scheme");
  ink.take(glass::Ink::Black);
  ink.show(inkRoot, glass::Role::Module, true);
  ink.show(inkRoot, glass::Role::Module);
  expect(inkRoot.paletteToneFade().has_value(), "showing the same ink again leaves its running turn alone");
  for (int i = 0; i < 200 && inkRoot.paletteToneFade().has_value(); ++i) {
    advance(16);
  }
  expect(onGlass->style().fill.r == light.label1.r, "content on glass ends in the ink the compositor picked");

  return g_ok ? 0 : 1;
}
