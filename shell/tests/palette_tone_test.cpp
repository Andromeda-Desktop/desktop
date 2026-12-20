#include "render/animation/animation_manager.h"
#include "render/scene/node.h"
#include "render/scene/glyph_node.h"
#include "render/scene/rect_node.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "wayland/glass_surface.h"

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

int main() {
  const Palette light = tokenPalette(true);
  const Palette dark = tokenPalette(false);
  setDarkPalette(dark);
  setPalette(light);
  expect(light.label1 != dark.label1, "light and dark label_1 differ");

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

  Node glassRoot;
  Box* ink1 = static_cast<Box*>(glassRoot.addChild(labelBox()));
  Box* ink2 = static_cast<Box*>(glassRoot.addChild(labelBox(ColorRole::Label2)));
  const Color tokenInk2 = ink2->style().fill;
  const ColorSpec windowFill = colorSpecFromRole(ColorRole::SolidRegular, 0.5F);
  Box* sheet = static_cast<Box*>(glassRoot.addChild(std::make_unique<Box>()));
  sheet->setFill(windowFill);
  const float baseAlpha = sheet->style().fill.a;
  for (const float strength : {0.0F, 1.0F}) {
    glassRoot.setHaloStrength(strength);
    expect(ink1->style().fill == light.label1, "a halo strength leaves label_1 at its token");
    expect(ink2->style().fill == tokenInk2, "a halo strength leaves label_2 at its token");
    expect(sheet->style().fill.a == baseAlpha, "a halo strength leaves a window fill at its alpha");
  }
  glassRoot.setHaloStrength(std::nullopt);
  expect(!glassRoot.haloStrength().has_value(), "a root with no halo strength has none");

  // A caller may empty a box of every child, its own background included.
  Box* emptied = static_cast<Box*>(glassRoot.addChild(labelBox()));
  while (!emptied->children().empty()) {
    (void)emptied->removeChild(emptied->children().back().get());
  }
  glassRoot.setHaloStrength(0.0F);
  const auto* background =
      emptied->children().empty() ? nullptr : dynamic_cast<const RectNode*>(emptied->children().front().get());
  expect(background != nullptr && background->style().fill == emptied->style().fill,
         "an emptied box draws its fill again on the next repaint");
  glassRoot.setHaloStrength(std::nullopt);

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

  Node haloRoot;
  haloRoot.setAnimationManager(&animations);
  haloRoot.glideHaloStrength(0.0F, spring);
  expect(haloRoot.haloStrength() == 0.0F, "the first halo strength applies at once");
  haloRoot.glideHaloStrength(1.0F, spring);
  expect(haloRoot.haloStrength() == 0.0F, "a later halo strength starts from the shown one");
  advance(16);
  expect(haloRoot.haloStrength().value_or(-1.0F) >= 0.0F && haloRoot.haloStrength().value_or(2.0F) <= 1.0F,
         "a halo glide stays between its ends");
  for (int i = 0; i < 200 && haloRoot.haloStrength() != 1.0F; ++i) {
    advance(16);
  }
  expect(haloRoot.haloStrength() == 1.0F, "a halo glide settles on its target");
  haloRoot.glideHaloStrength(0.0F, spring);
  advance(16);
  haloRoot.setHaloStrength(0.5F);
  for (int i = 0; i < 20; ++i) {
    advance(16);
  }
  expect(haloRoot.haloStrength() == 0.5F, "setting a halo strength ends a running glide");

  for (const auto& scheme : {light, dark}) {
    setPalette(scheme);
    Node app;
    auto* content = static_cast<Box*>(app.addChild(labelBox()));
    Style::setGlass(glass::Settings{}, true);
    LiquidAppearance appearance;
    Node island;
    auto* label = static_cast<Box*>(island.addChild(labelBox()));
    auto* text = island.addChild(std::make_unique<Label>());
    auto* icon = island.addChild(std::make_unique<Glyph>());
    const auto* textInk = static_cast<TextNode*>(text->children().front().get());
    const auto* glyphInk = static_cast<GlyphNode*>(icon->children().front().get());
    for (const float y : {0.0F, 0.5F, 1.0F}) {
      appearance.sample({y, y, y});
      appearance.apply(island);
      expect(appearance.paletteTone() == glassTone(glass::Kind::Shape), "glass that does not flip keeps white ink");
      expect(appearance.material().tint == 0.0F, "a probe cannot add a glass fill");
      expect(label->style().fill.r == 1.0F && label->style().fill.a == 1.0F, "primary ink is opaque white");
      expect(!appearance.sample({y, y, y}), "a repeated sample leaves a settled appearance");
      expect(content->style().fill == scheme.label1, "glass sampling leaves app content in its scheme");
      expect(textInk->hasShadow() && textInk->shadowBlur() > 0.0F, "glass text has a blurred halo");
      expect(glyphInk->hasShadow() && glyphInk->shadowBlur() > 0.0F, "glass glyphs have a blurred halo");
    }
    for (float tint : {0.0F, 0.5F, 1.0F}) {
      Style::setGlass({.liquidTint = tint}, true);
      const auto curve = glass::transmission(tint, true);
      for (auto role : {ColorRole::Label1, ColorRole::Label2}) {
        static_cast<Label*>(text)->setColor(colorSpecFromRole(role));
        expect(textInk->shadowColor().a < 0.1F && glyphInk->shadowColor().a < 0.1F,
               "a bright page keeps glass label and icon shadows faint");
        const float backing = curve.a - curve.b;
        const float ink = std::lerp(backing, textInk->color().r, textInk->color().a);
        const auto luminance = [](float v) { return relativeLuminance(rgba(v, v, v, 1.0F)); };
        expect((luminance(ink) + 0.05F) / (luminance(backing) + 0.05F) >= 4.5F,
               "Increase Contrast supports glass labels on white even outside the ink shadow");
      }
    }
    Style::setGlass({}, true);
    appearance.sample({0.5F, 0.5F, 0.5F});
    appearance.apply(island);
    const float plainShadow = textInk->shadowColor().a;
    appearance.sample({0.5F, 0.0F, 1.0F});
    appearance.apply(island);
    expect(textInk->shadowColor().a > plainShadow, "busy detail strengthens the text halo");
    app.addChild(island.removeChild(text));
    app.addChild(island.removeChild(icon));
    expect(!textInk->hasShadow() && !glyphInk->hasShadow(), "moving to app content removes both halos");
    expect(!appearance.sample({-1.0F, 0.0F, 1.0F}), "glass ignores invalid samples");

    LiquidAppearance pill;
    pill.setFlips(true);
    Node pillNode;
    auto* pillText = pillNode.addChild(std::make_unique<Label>());
    const auto* pillInk = static_cast<TextNode*>(pillText->children().front().get());
    expect(pill.sample({0.9F, 0.8F, 1.0F}), "a flipping pill measures its first backdrop");
    pill.apply(pillNode);
    expect(pill.ink() == glass::Ink::Dark && pill.paletteTone() == PaletteTone::Light,
           "a pill over a bright backdrop takes dark ink");
    expect(pillInk->color().r < 0.5F && !pillInk->hasShadow(), "dark ink is dark and has no halo");
    pill.sample({0.7F, 0.65F, 0.8F});
    expect(pill.ink() == glass::Ink::Dark, "a backdrop inside the band keeps the ink");
    pill.sample({0.4F, 0.3F, 0.9F});
    pill.apply(pillNode);
    expect(pill.ink() == glass::Ink::White && pill.paletteTone() == glassTone(glass::Kind::Shape),
           "a dark patch under the pill turns it to white ink");
    expect(pillInk->color().r > 0.9F && pillInk->hasShadow(), "white ink comes back with its halo");

    pill.sample({0.9F, 0.8F, 1.0F});
    LiquidAppearance card = pill;
    card.keepWhite(true);
    card.sample({0.3F, 0.2F, 0.5F});
    expect(card.ink() == glass::Ink::White, "an open card may turn to white ink");
    card.sample({0.9F, 0.8F, 1.0F});
    expect(card.ink() == glass::Ink::White, "an open card never turns back to dark ink");

    Style::setGlass({.reduceTransparency = true}, true);
    expect(glassTone(glass::Kind::Shape) == PaletteTone::Scheme, "opaque surfaces retain scheme ink");
    pill.sample({0.95F, 0.9F, 1.0F});
    expect(pill.paletteTone() == PaletteTone::Scheme, "Reduce Transparency keeps scheme ink on a flipping pill");
  }

  return g_ok ? 0 : 1;
}
