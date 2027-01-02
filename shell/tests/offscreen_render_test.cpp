#include "render/core/color.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/image_node.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "render/scene/text_node.h"
#include "render/scene/wallpaper_node.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

  // `text` as `context` draws it; with `spans` its second line is red.
  std::vector<std::uint8_t> drawText(RenderContext& context, std::string_view text, bool spans) {
    constexpr std::uint32_t kSide = 320;
    RenderTarget target;
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    target.setLogicalSize(kSide, kSide);
    target.resize(kSide, kSide);
    Node root;
    root.setSize(kSide, kSide);
    auto node = std::make_unique<TextNode>();
    node->setPosition(4.0F, 24.0F);
    node->setFontSize(15.0F);
    node->setColor(rgba(1.0F, 1.0F, 1.0F));
    node->setMaxWidth(200.0F);
    node->setHangWraps(true);
    node->setText(text);
    if (spans) {
      const auto first = static_cast<std::uint32_t>(text.find('\n') + 1);
      const auto last = static_cast<std::uint32_t>(text.find('\n', first));
      node->setSpans(std::make_shared<const TextSpans>(TextSpans{{.first = first, .last = last, .ink = 0xFF0000FFU}}));
    }
    root.addChild(std::move(node));
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kSide) * kSide * 4);
    const bool drawn = context.renderScene(target, &root) && context.readPixels(target, pixels);
    target.destroy();
    return drawn ? pixels : std::vector<std::uint8_t>{};
  }

  // Lines drawn before keep their glyphs: a text of them looks as it does where nothing is kept.
  int keptGlyphsCase(GlSharedContext& shared) {
    constexpr std::string_view kFirst =
        "one line\n  a line that wraps because it is long enough\nहिन्दी में लिखा\nسلام عليكم\n\tsmile 🙂 end";
    constexpr std::string_view kNext =
        "  a line that wraps because it is long enough\nहिन्दी में लिखा\nسلام عليكم\n\tsmile 🙂 end\nnew line";
    for (const bool spans : {false, true}) {
      const auto alone = [&](std::string_view text) {
        RenderContext fresh;
        fresh.initialize(shared);
        auto pixels = drawText(fresh, text, spans);
        fresh.cleanup();
        return pixels;
      };
      const auto first = alone(kFirst);
      const auto next = alone(kNext);
      TEST_CHECK(!first.empty() && !next.empty() && first != next);
      RenderContext context;
      context.initialize(shared);
      TEST_CHECK(drawText(context, kFirst, spans) == first);
      TEST_CHECK(drawText(context, kNext, spans) == next);
      // The glyphs lie elsewhere once the page was cleared.
      context.invalidateGlyphTexturesNextFrame();
      TEST_CHECK(!drawText(context, "zyxw other letters first", false).empty());
      TEST_CHECK(drawText(context, kFirst, spans) == first);
      TEST_CHECK(drawText(context, kNext, spans) == next);
      context.cleanup();
    }
    return 0;
  }

} // namespace

TEST_MAIN(offscreen_render) {
  constexpr std::uint32_t kSize = 16;
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);

  RenderTarget target;
  target.createOffscreen(context);
  target.setContentScale(1.0F);
  target.setLogicalSize(kSize, kSize);
  target.resize(kSize, kSize);

  Node root;
  root.setSize(kSize, kSize);
  auto rect = std::make_unique<RectNode>();
  rect->setSize(kSize, kSize / 2);
  rect->setStyle({.fill = rgba(1.0F, 0.0F, 0.0F), .noAa = true});
  root.addChild(std::move(rect));

  std::vector<std::uint8_t> pixels(kSize * kSize * 4);
  TEST_CHECK(!context.readPixels(target, pixels));
  TEST_CHECK(context.renderScene(target, &root));
  TEST_CHECK(context.readPixels(target, pixels));

  const auto at = [&pixels](std::uint32_t x, std::uint32_t y) { return &pixels[(y * kSize + x) * 4]; };
  // The rect fills the top half: rows come top-down.
  TEST_CHECK(at(4, 2)[0] == 255 && at(4, 2)[1] == 0 && at(4, 2)[3] == 255);
  TEST_CHECK(at(4, 12)[3] == 0);

  // A smoothed rect with sharp corners on whole pixels covers each of its pixels fully, wherever it starts and ends.
  auto* sharp = static_cast<RectNode*>(root.children().front().get());
  sharp->setStyle({.fill = rgba(1.0F, 0.0F, 0.0F)});
  for (std::uint32_t place = 0; place < 16; ++place) {
    const std::uint32_t x = 2 + (place & 1U);
    const std::uint32_t y = 2 + (place >> 1U & 1U);
    const std::uint32_t w = 8 + (place >> 2U & 1U);
    const std::uint32_t h = 8 + (place >> 3U);
    sharp->setPosition(static_cast<float>(x), static_cast<float>(y));
    sharp->setSize(static_cast<float>(w), static_cast<float>(h));
    TEST_CHECK(context.renderScene(target, &root));
    TEST_CHECK(context.readPixels(target, pixels));
    int wrong = 0;
    for (std::uint32_t py = 0; py < kSize; ++py) {
      for (std::uint32_t px = 0; px < kSize; ++px) {
        const bool inside = px >= x && px < x + w && py >= y && py < y + h;
        wrong += at(px, py)[3] != (inside ? 255 : 0) ? 1 : 0;
      }
    }
    TEST_CHECK(wrong == 0);
  }
  target.destroy();

  // An image at a fractional origin draws on whole buffer pixels: no edge pixel is partly covered.
  constexpr std::uint32_t kScaledSize = 20;
  constexpr int kImageSide = 10;
  RenderTarget scaled;
  scaled.createOffscreen(context);
  scaled.setContentScale(1.25F);
  scaled.setLogicalSize(16, 16);
  scaled.resize(kScaledSize, kScaledSize);
  const std::vector<std::uint8_t> white(static_cast<std::size_t>(kImageSide * kImageSide * 4), 255);
  const TextureHandle texture = context.textureManager().loadFromRgba(white.data(), kImageSide, kImageSide);
  TEST_CHECK(texture.id != 0);
  Node scaledRoot;
  scaledRoot.setSize(16, 16);
  auto image = std::make_unique<ImageNode>();
  image->setPosition(3.3F, 3.3F);
  image->setFrameSize(8.0F, 8.0F);
  image->setTextureSize(kImageSide, kImageSide);
  image->setTextureId(texture.id);
  scaledRoot.addChild(std::move(image));
  std::vector<std::uint8_t> scaledPixels(kScaledSize * kScaledSize * 4);
  TEST_CHECK(context.renderScene(scaled, &scaledRoot));
  TEST_CHECK(context.readPixels(scaled, scaledPixels));
  int partial = 0;
  for (std::size_t i = 3; i < scaledPixels.size(); i += 4) {
    partial += scaledPixels[i] != 0 && scaledPixels[i] != 255 ? 1 : 0;
  }
  TEST_CHECK(partial == 0);
  scaled.destroy();

  // Edge fade: an opaque child of a clipping node goes clear toward the faded edges and stays opaque between them.
  RenderTarget faded;
  faded.createOffscreen(context);
  faded.setContentScale(1.0F);
  faded.setLogicalSize(kSize, 32);
  faded.resize(kSize, 32);
  Node fadedRoot;
  fadedRoot.setSize(kSize, 32);
  auto viewport = std::make_unique<Node>();
  viewport->setSize(kSize, 32);
  viewport->setClipChildren(true);
  viewport->setEdgeFade(4.0F, 12.0F);
  auto row = std::make_unique<RectNode>();
  row->setSize(kSize, 64);
  row->setStyle({.fill = rgba(0.0F, 1.0F, 0.0F), .noAa = true});
  viewport->addChild(std::move(row));
  fadedRoot.addChild(std::move(viewport));
  std::vector<std::uint8_t> fadedPixels(kSize * 32 * 4);
  TEST_CHECK(context.renderScene(faded, &fadedRoot));
  TEST_CHECK(context.readPixels(faded, fadedPixels));
  const auto alpha = [&fadedPixels](std::uint32_t y) { return int{fadedPixels[(y * kSize + 8) * 4 + 3]}; };
  TEST_CHECK(alpha(0) < 40);
  TEST_CHECK(alpha(10) == 255 && alpha(19) == 255);
  TEST_CHECK(alpha(31) < 20);
  for (std::uint32_t y = 21; y < 32; ++y) {
    TEST_CHECK(alpha(y) <= alpha(y - 1));
  }
  TEST_CHECK(alpha(26) > 40 && alpha(26) < 215);

  // Sideways, from the edges of the clip: here they lie 2 px outside the node.
  Node* sideways = fadedRoot.children().front().get();
  sideways->setPosition(2.0F, 0.0F);
  sideways->setSize(kSize - 4, 32);
  sideways->setClipOutset(2.0F, 2.0F, 0.0F);
  sideways->setEdgeFade(4.0F, 4.0F, true);
  sideways->children().front()->setPosition(-2.0F, 0.0F);
  TEST_CHECK(context.renderScene(faded, &fadedRoot));
  TEST_CHECK(context.readPixels(faded, fadedPixels));
  const auto across = [&fadedPixels](std::uint32_t x) { return int{fadedPixels[(16 * kSize + x) * 4 + 3]}; };
  TEST_CHECK(across(0) < 40 && across(kSize - 1) < 40);
  TEST_CHECK(across(2) > 40 && across(2) < 215);
  TEST_CHECK(across(5) == 255 && across(kSize - 6) == 255 && alpha(0) == 255 && alpha(31) == 255);
  faded.destroy();

  // A transition frozen halfway and used as the source of the next one shows the same pixels, whatever the fill mode.
  const auto offscreen = [&context](RenderTarget& frame) {
    frame.createOffscreen(context);
    frame.setContentScale(1.0F);
    frame.setLogicalSize(kSize, kSize);
    frame.resize(kSize, kSize);
  };
  RenderTarget screen;
  offscreen(screen);
  Node wallRoot;
  wallRoot.setSize(kSize, kSize);
  auto wallNode = std::make_unique<WallpaperNode>();
  WallpaperNode* wall = wallNode.get();
  wall->setSize(kSize, kSize);
  wallRoot.addChild(std::move(wallNode));
  const Color red = rgba(1.0F, 0.0F, 0.0F);
  const Color blue = rgba(0.0F, 0.0F, 1.0F);
  wall->setSources(WallpaperSourceKind::Color, {}, red, WallpaperSourceKind::Color, {}, blue, 0, 0, 0, 0);
  wall->setTransition(WallpaperTransition::Wipe, 0.5F, {.direction = 3.0F, .smoothness = 0.1F});
  wall->setFillMode(WallpaperFillMode::Fit);
  std::vector<std::uint8_t> before(pixels.size());
  std::vector<std::uint8_t> after(pixels.size());
  TEST_CHECK(context.renderScene(screen, &wallRoot));
  TEST_CHECK(context.readPixels(screen, before));
  TEST_CHECK(before[2] == 255 && before[(kSize - 1) * kSize * 4] == 255);

  RenderTarget still;
  const TextureId frozen = context.renderStill(still, screen, wallRoot);
  TEST_CHECK(frozen.valid());
  wall->setSources(WallpaperSourceKind::Frame, frozen, red, WallpaperSourceKind::Color, {}, rgba(0.0F, 1.0F, 0.0F), 0, 0, 0, 0);
  wall->setTransition(WallpaperTransition::Fade, 0.0F, {});
  TEST_CHECK(context.renderScene(screen, &wallRoot));
  TEST_CHECK(context.readPixels(screen, after));
  TEST_CHECK(before == after);
  still.destroy();
  screen.destroy();
  context.cleanup();
  const int rc = keptGlyphsCase(shared);
  shared.cleanup();
  return rc;
}
