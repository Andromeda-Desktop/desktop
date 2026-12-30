// Letters that join lie on one another: the headline of Devanagari, the strokes of Arabic, tightly set Latin. In a
// see-through colour the text is still one shape, so no pixel shows more ink than the colour itself. Player's grey
// Nepali lyrics had dark marks at every join in light mode and bright ones in dark mode.
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <print>
#include <string>
#include <utility>
#include <vector>

namespace {

  constexpr std::uint32_t kW = 480;
  constexpr std::uint32_t kH = 64;
  constexpr float kSize = 30.0F;

  // The strongest ink of a see-through text, as a share of the full step from the background to the letters' colour.
  struct Case {
    std::string name;
    std::string text;
    float tracking = 0.0F;
    bool spans = false; // the colour comes from a span, as in Editor and in formatted text
  };

  float strongestInk(RenderContext& context, const Case& test, bool dark, float alpha) {
    RenderTarget target;
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    target.setLogicalSize(kW, kH);
    target.resize(kW, kH);
    Node root;
    root.setSize(kW, kH);
    auto* page = static_cast<Box*>(root.addChild(std::make_unique<Box>()));
    const float paper = dark ? 0.0F : 1.0F;
    page->setFill(rgba(paper, paper, paper, 1.0F));
    auto* label = static_cast<Label*>(root.addChild(std::make_unique<Label>()));
    label->setFontSize(kSize);
    label->setTracking(test.tracking);
    label->setText(test.text);
    const float ink = 1.0F - paper;
    if (test.spans) {
      const std::uint32_t rgb = dark ? 0xFFFFFF00U : 0U;
      TextSpan span;
      span.last = static_cast<std::uint32_t>(test.text.size());
      span.ink = rgb | static_cast<std::uint32_t>(alpha * 255.0F);
      label->setSpans(std::make_shared<const TextSpans>(TextSpans{span}));
      label->setColor(rgba(ink, ink, ink, 1.0F));
    } else {
      label->setColor(rgba(ink, ink, ink, alpha));
    }
    page->arrange(target.renderer(), {.x = 0.0F, .y = 0.0F, .width = kW, .height = kH});
    label->arrange(target.renderer(), {.x = 8.0F, .y = 8.0F, .width = kW - 16.0F, .height = kH - 16.0F});
    TEST_CHECK(context.renderScene(target, &root));
    std::vector<std::uint8_t> pixels(std::size_t{kW} * kH * 4);
    TEST_CHECK(context.readPixels(target, pixels));
    if (const char* dir = std::getenv("JOINED_LETTERS_SHOTS"); dir != nullptr) {
      std::ofstream(std::string(dir) + "/" + test.name + (dark ? "-dark.rgba" : "-light.rgba"), std::ios::binary)
          .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    }
    int most = 0;
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
      most = std::max(most, dark ? int{pixels[i]} : 255 - int{pixels[i]});
    }
    target.destroy();
    return static_cast<float>(most) / 255.0F;
  }

} // namespace

TEST_MAIN(joined_letters_render) {
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);

  // Latin set this tightly overlaps in every font, so the check holds on a computer without Nepali or Arabic fonts.
  const std::vector<Case> cases{
      {.name = "latin", .text = "HHHHHH mmmm", .tracking = -0.2F},
      {.name = "latin-span", .text = "HHHHHH mmmm", .tracking = -0.2F, .spans = true},
      {.name = "nepali", .text = "नेपाली भाषामा लेखिएको गीत"},
      {.name = "nepali-span", .text = "नेपाली भाषामा लेखिएको गीत", .spans = true},
      {.name = "arabic", .text = "العربية: عنوان الأغنية"},
      {.name = "english", .text = "Plain English letters"},
  };
  bool ok = true;
  for (const Case& test : cases) {
    for (const bool dark : {false, true}) {
      constexpr float kAlpha = 0.5F;
      const float most = strongestInk(context, test, dark, kAlpha);
      // Drawn at all, and never stronger than its colour: two letters on one another would reach 0.75.
      if (most < kAlpha - 0.1F || most > kAlpha + 0.02F) {
        std::println(
            stderr, "{} in {} mode: strongest ink {} for a colour of {}", test.name, dark ? "dark" : "light", most,
            kAlpha
        );
        ok = false;
      }
    }
  }

  context.cleanup();
  shared.cleanup();
  TEST_CHECK(ok);
  return 0;
}
