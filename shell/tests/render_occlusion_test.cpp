// Model test: a damage repaint (repaint passes, occlusion cull, rounded clips skipped away from corners) must give the
// same pixels as a full repaint of the same scene, for random scenes and random edits.
#include "render/core/color.h"
#include "render/core/texture_manager.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/image_node.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <GLES2/gl2.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <print>
#include <random>
#include <utility>
#include <vector>

namespace {

  constexpr std::uint32_t kSize = 384;
  constexpr float kS = 4.0F; // scene units to pixels: edits stay small against the target
  constexpr int kSeeds = 800;
  constexpr int kEdits = 8;

  struct Scene {
    Node root;
    std::vector<RectNode*> rects;
    std::vector<Node*> groups;
    // A small rect beside each card, in the card's parent: edits move it onto the card's corners and edges.
    std::vector<std::pair<RectNode*, const RectNode*>> edgeRects;
    Node* content = nullptr; // scrolled content inside a clipping viewport, as in a list or grid view
    std::vector<Node*> faded; // clipping nodes whose children fade at the top and bottom edges
    std::vector<RectNode*> contentRects;
  };

  float pick(std::mt19937& rng, float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng); }
  bool chance(std::mt19937& rng, float p) { return pick(rng, 0.0F, 1.0F) < p; }

  // One number per statement, here and below: compilers draw the arguments of one call in different orders, and the same
  // seed would give each its own scenes.
  Color randomColor(std::mt19937& rng, float alpha) {
    const float b = pick(rng, 0, 1);
    const float g = pick(rng, 0, 1);
    const float r = pick(rng, 0, 1);
    return rgba(r, g, b, alpha);
  }

  RoundedRectStyle randomStyle(std::mt19937& rng) {
    const bool opaque = chance(rng, 0.6F);
    RoundedRectStyle style;
    const float fillAlpha = opaque ? 1.0F : pick(rng, 0.2F, 0.9F);
    style.fill = randomColor(rng, fillAlpha);
    const float borderAlpha = pick(rng, 0.0F, 1.0F);
    style.border = randomColor(rng, borderAlpha);
    const float r = chance(rng, 0.5F) ? pick(rng, 0.0F, 24.0F) : 0.0F;
    style.radius = Radii(r, r, r, r);
    style.softness = chance(rng, 0.5F) ? 1.0F : 0.0F;
    style.borderWidth = chance(rng, 0.3F) ? pick(rng, 0.5F, 3.0F) : 0.0F;
    if (style.fill.a < 0.3F) { // a rect that holds a place and paints nothing, until an edit gives it a style that does
      style.fill.a = 0.0F;
      style.borderWidth = 0.0F;
    }
    return style;
  }

  void placeRandomly(std::mt19937& rng, Node& node) {
    const float y = kS * pick(rng, -16.0F, 80.0F);
    const float x = kS * pick(rng, -16.0F, 80.0F);
    node.setPosition(x, y);
    const float height = kS * pick(rng, 8.0F, 96.0F);
    const float width = kS * pick(rng, 8.0F, 96.0F);
    node.setSize(width, height);
  }

  void addRect(std::mt19937& rng, Scene& scene, Node& parent, bool small) {
    auto rect = std::make_unique<RectNode>();
    placeRandomly(rng, *rect);
    if (small) {
      const float height = pick(rng, 3.0F, 32.0F);
      const float width = pick(rng, 3.0F, 32.0F);
      rect->setSize(width, height);
    }
    rect->setStyle(randomStyle(rng));
    if (chance(rng, 0.15F)) {
      rect->setOpacity(pick(rng, 0.3F, 1.0F));
    }
    if (small) {
      scene.rects.push_back(rect.get());
    }
    parent.addChild(std::move(rect));
  }

  // An opaque card that fills its parent, as an app pane or a terminal card: the usual occluder.
  void addCard(std::mt19937& rng, Scene& scene, Node& parent) {
    auto card = std::make_unique<RectNode>();
    const float inset = chance(rng, 0.5F) ? 0.0F : pick(rng, 0.0F, std::min(parent.width(), parent.height()) / 4.0F);
    card->setPosition(inset, inset);
    card->setSize(parent.width() - 2.0F * inset, parent.height() - 2.0F * inset);
    RoundedRectStyle style = randomStyle(rng);
    style.fill.a = 1.0F;
    if (chance(rng, 0.4F)) {
      style.radius = Radii(0.0F); // a square card under a rounded group clip needs the clip
    } else if (chance(rng, 0.5F)) {
      // Whole-node damage carries 16 px of slack: only a large corner leaves a gap a repaint inside the card reaches.
      style.radius = Radii(std::min(pick(rng, 40.0F, 120.0F), std::min(card->width(), card->height()) / 2.0F));
    }
    card->setStyle(style);
    const RectNode* cardNode = card.get();
    parent.addChild(std::move(card));
    auto edge = std::make_unique<RectNode>();
    const float height = pick(rng, 2.0F, 12.0F);
    const float width = pick(rng, 2.0F, 12.0F);
    edge->setSize(width, height);
    edge->setStyle(randomStyle(rng));
    scene.edgeRects.emplace_back(edge.get(), cardNode);
    parent.addChild(std::move(edge));
  }

  void build(std::mt19937& rng, Scene& scene) {
    scene.root.setSize(kSize, kSize);
    scene.groups.push_back(&scene.root);
    if (chance(rng, 0.7F)) {
      addCard(rng, scene, scene.root);
    }
    const int groups = std::uniform_int_distribution(0, 3)(rng);
    for (int g = 0; g < groups; ++g) {
      auto group = std::make_unique<Node>();
      placeRandomly(rng, *group);
      if (chance(rng, 0.6F)) {
        group->setClipChildren(true);
      }
      if (chance(rng, 0.5F)) {
        const float r = pick(rng, 2.0F, 20.0F);
        group->setClipRadii(Radii(r, r, r, r));
      }
      if (chance(rng, 0.2F)) {
        group->setOpacity(pick(rng, 0.4F, 1.0F));
      }
      if (group->clipChildren() && chance(rng, 0.25F)) {
        const float bottom = pick(rng, 2.0F, 60.0F);
        const float top = chance(rng, 0.5F) ? pick(rng, 2.0F, 60.0F) : 0.0F;
        group->setEdgeFade(top, bottom);
        scene.faded.push_back(group.get());
      }
      if (chance(rng, 0.7F)) {
        addCard(rng, scene, *group);
      }
      Node* parent = scene.groups[std::uniform_int_distribution<std::size_t>(0, scene.groups.size() - 1)(rng)];
      scene.groups.push_back(group.get());
      parent->addChild(std::move(group));
    }
    if (chance(rng, 0.5F)) {
      auto viewport = std::make_unique<Node>();
      placeRandomly(rng, *viewport);
      viewport->setClipChildren(true);
      if (chance(rng, 0.5F)) {
        const float bottom = pick(rng, 4.0F, 96.0F);
        const float top = pick(rng, 0.0F, 96.0F);
        viewport->setEdgeFade(top, bottom);
        scene.faded.push_back(viewport.get());
      }
      auto content = std::make_unique<Node>();
      content->setPosition(0.0F, -viewport->height());
      content->setSize(viewport->width(), viewport->height() * 3.0F);
      scene.content = content.get();
      const int rows = std::uniform_int_distribution(3, 8)(rng);
      for (int i = 0; i < rows; ++i) {
        addRect(rng, scene, *content, true);
        scene.contentRects.push_back(scene.rects.back());
      }
      viewport->addChild(std::move(content));
      scene.root.addChild(std::move(viewport));
    }
    const int rects = std::uniform_int_distribution(2, 10)(rng);
    for (int i = 0; i < rects; ++i) {
      Node& parent = *scene.groups[std::uniform_int_distribution<std::size_t>(0, scene.groups.size() - 1)(rng)];
      addRect(rng, scene, parent, chance(rng, 0.7F));
    }
    if (scene.rects.empty()) {
      addRect(rng, scene, scene.root, true);
    }
  }

  // One small edit, so the next frame repaints only part of the target.
  void edit(std::mt19937& rng, Scene& scene) {
    if (!scene.faded.empty() && chance(rng, 0.1F)) {
      // A scroll reaches or leaves an end: the fade at that edge grows, shrinks or goes.
      Node* node = scene.faded[std::uniform_int_distribution<std::size_t>(0, scene.faded.size() - 1)(rng)];
      const float bottom = chance(rng, 0.3F) ? 0.0F : pick(rng, 0.0F, 96.0F);
      const float top = chance(rng, 0.3F) ? 0.0F : pick(rng, 0.0F, 96.0F);
      node->setEdgeFade(top, bottom);
      return;
    }
    if (scene.content != nullptr && chance(rng, 0.35F)) {
      scene.content->setPosition(0.0F, scene.content->y() + kS * pick(rng, -6.0F, 6.0F));
      return;
    }
    if (!scene.contentRects.empty() && chance(rng, 0.3F)) {
      // After a scroll: a row moves, hides or goes away while its painted bounds are from before the scroll.
      const std::size_t i = std::uniform_int_distribution<std::size_t>(0, scene.contentRects.size() - 1)(rng);
      RectNode* rect = scene.contentRects[i];
      switch (std::uniform_int_distribution(0, 2)(rng)) {
      case 0: rect->setPosition(rect->x() + kS * pick(rng, -8.0F, 8.0F), rect->y()); break;
      case 1: rect->setVisible(!rect->visible()); break;
      default:
        std::erase(scene.rects, rect);
        scene.contentRects.erase(scene.contentRects.begin() + static_cast<std::ptrdiff_t>(i));
        rect->parent()->removeChild(rect);
        if (scene.rects.empty()) {
          addRect(rng, scene, scene.root, true);
        }
        break;
      }
      return;
    }
    if (scene.rects.size() > 1 && chance(rng, 0.08F)) {
      const auto it = scene.rects.begin() + std::uniform_int_distribution<std::ptrdiff_t>(
                                                 0, static_cast<std::ptrdiff_t>(scene.rects.size()) - 1
                                             )(rng);
      std::erase(scene.contentRects, *it);
      (*it)->parent()->removeChild(*it);
      scene.rects.erase(it);
      return;
    }
    if (!scene.edgeRects.empty() && chance(rng, 0.5F)) {
      const auto [rect, card] =
          scene.edgeRects[std::uniform_int_distribution<std::size_t>(0, scene.edgeRects.size() - 1)(rng)];
      if (chance(rng, 0.5F)) {
        RoundedRectStyle style = randomStyle(rng);
        style.fill.a = pick(rng, 0.2F, 0.9F); // what the card hides must show through
        rect->setStyle(style); // in place: the repaint stays inside the corner
        return;
      }
      const float x = chance(rng, 0.5F) ? card->x() : card->x() + card->width();
      const float y = chance(rng, 0.5F) ? card->y() : card->y() + card->height();
      const bool alongX = chance(rng, 0.3F);
      const bool alongY = !alongX && chance(rng, 0.4F);
      // Mostly inside the corner square, where the arc, the border and the edge antialiasing are.
      const float inX = x == card->x() ? 1.0F : -1.0F;
      const float inY = y == card->y() ? 1.0F : -1.0F;
      const float w = rect->width();
      const float h = rect->height();
      const float toY = alongY ? card->y() + pick(rng, 0.0F, card->height())
                               : y + (inY > 0 ? pick(rng, -4.0F, 40.0F) : -h - pick(rng, -4.0F, 40.0F));
      const float toX = alongX ? card->x() + pick(rng, 0.0F, card->width())
                               : x + (inX > 0 ? pick(rng, -4.0F, 40.0F) : -w - pick(rng, -4.0F, 40.0F));
      rect->setPosition(toX, toY);
      return;
    }
    if (scene.groups.size() > 1 && chance(rng, 0.1F)) {
      // A layout resizes a group in place: its children keep their pixels, but the clip shows more or less of them.
      Node* group = scene.groups[std::uniform_int_distribution<std::size_t>(1, scene.groups.size() - 1)(rng)];
      const float height = group->height() * pick(rng, 0.4F, 1.6F);
      const float width = group->width() * pick(rng, 0.4F, 1.6F);
      group->setSize(width, height);
      return;
    }
    if (scene.groups.size() > 1 && chance(rng, 0.15F)) {
      // A group moves or resizes: what its clip showed before must repaint too.
      placeRandomly(rng, *scene.groups[std::uniform_int_distribution<std::size_t>(1, scene.groups.size() - 1)(rng)]);
      return;
    }
    RectNode* rect = scene.rects[std::uniform_int_distribution<std::size_t>(0, scene.rects.size() - 1)(rng)];
    switch (std::uniform_int_distribution(0, 4)(rng)) {
    case 0: {
      const float y = kS * pick(rng, -8.0F, 96.0F);
      const float x = kS * pick(rng, -8.0F, 96.0F);
      rect->setPosition(x, y);
      break;
    }
    case 1: rect->setStyle(randomStyle(rng)); break;
    case 2: {
      const float height = pick(rng, 2.0F, 32.0F);
      const float width = pick(rng, 2.0F, 32.0F);
      rect->setSize(width, height);
      break;
    }
    case 3: rect->setOpacity(chance(rng, 0.5F) ? 1.0F : pick(rng, 0.2F, 1.0F)); break;
    default: rect->setVisible(!rect->visible()); break;
    }
  }

  std::vector<std::uint8_t> render(RenderContext& context, RenderTarget& target, Node& root) {
    std::vector<std::uint8_t> pixels(kSize * kSize * 4);
    context.renderScene(target, &root);
    root.clearDirty(); // as Surface does after a frame
    TEST_CHECK(context.readPixels(target, pixels));
    return pixels;
  }

  // How far a channel may be off. A repaint crops a fading node's layer, which can put a vertex on the next 1/256 pixel;
  // one draw then rounds one step apart, and content that goes through a layer is rounded twice.
  int tolerance(const Scene& scene, std::size_t px) {
    const auto x = static_cast<float>(px % kSize) + 0.5F;
    const auto y = static_cast<float>(px / kSize) + 0.5F;
    const bool layered = std::ranges::any_of(scene.faded, [&](const Node* node) {
      float left = 0.0F;
      float top = 0.0F;
      for (const Node* at = node; at != nullptr; at = at->parent()) {
        left += at->x();
        top += at->y();
      }
      return node->fadesChildren() && x >= left && x < left + node->width() && y >= top && y < top + node->height();
    });
    return layered ? 2 : 1;
  }

  void prepare(RenderContext& context, RenderTarget& target) {
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    target.setLogicalSize(kSize, kSize);
    target.resize(kSize, kSize);
  }

  // An opaque child that reaches past its parent's rounded clip hides nothing there: what lies behind still repaints.
  void checkRoundedOccluder(RenderContext& context, RenderTarget& partial, RenderTarget& full) {
    for (const bool outset : {false, true}) {
      for (const float x : {72.0F, 112.0F}) {
        // x=72 straddles the original clip edge, x=112 is entirely exterior.
        Node root;
        root.setSize(kSize, kSize);
        auto backing = std::make_unique<RectNode>();
        backing->setPosition(x, 48.0F);
        backing->setSize(16.0F, 16.0F);
        backing->setStyle(RoundedRectStyle{.fill = rgba(1, 0, 0, 1), .softness = 0.0F});
        RectNode* tile = backing.get();
        root.addChild(std::move(backing));
        auto parent = std::make_unique<Node>();
        parent->setPosition(32.0F, 32.0F);
        parent->setSize(48.0F, 64.0F);
        parent->setClipRadii(Radii(8.0F));
        if (outset) {
          parent->setClipChildren(true);
          parent->setClipOutset(0.0F, 64.0F, 0.0F, 0.0F);
        }
        auto child = std::make_unique<RectNode>();
        child->setSize(128.0F, 64.0F);
        child->setStyle(RoundedRectStyle{.fill = rgba(0, 0, 1, 1), .softness = 0.0F});
        parent->addChild(std::move(child));
        root.addChild(std::move(parent));
        partial.forgetPixels();
        const auto before = render(context, partial, root);
        const auto outside = (static_cast<std::size_t>(56) * kSize + static_cast<std::size_t>(x + 12)) * 4;
        TEST_CHECK(before[outside] == 255 && before[outside + 1] == 0);
        tile->setStyle(RoundedRectStyle{.fill = rgba(0, 1, 0, 1), .softness = 0.0F});
        root.clearDirty();
        tile->markPaintDirty(DamageRect{0, 0, 16, 16});
        const auto got = render(context, partial, root);
        full.forgetPixels();
        const auto want = render(context, full, root);
        TEST_CHECK(want[outside] == 0 && want[outside + 1] == 255);
        TEST_CHECK(got == want);
      }
    }
  }

  // More nested rounded clips than the shaders take at once cut like the few that draw the same shape.
  void checkDeepRoundedClips(RenderContext& context, RenderTarget& target, RenderTarget& second) {
    constexpr auto alphaAt = [](const std::vector<std::uint8_t>& pixels, std::size_t x, std::size_t y) {
      return pixels[(y * kSize + x) * 4 + 3];
    };
    struct Nested {
      std::unique_ptr<Node> root;
      RectNode* leaf = nullptr;
    };
    const auto nested = [](int count, bool inset, float outerRadius = 32.0F) {
      Nested out{.root = std::make_unique<Node>()};
      out.root->setSize(kSize, kSize);
      Node* parent = out.root.get();
      float size = 64.0F;
      for (int i = 0; i < count; ++i) {
        auto clip = std::make_unique<Node>();
        const float step = inset && i > 0 ? 1.0F : 0.0F;
        size -= 2.0F * step;
        clip->setPosition(step, step);
        clip->setSize(size, size);
        clip->setClipChildren(true);
        clip->setClipRadii(Radii(i == 0 ? outerRadius : 1.0F));
        Node* next = clip.get();
        parent->addChild(std::move(clip));
        parent = next;
      }
      auto leaf = std::make_unique<RectNode>();
      leaf->setSize(size, size);
      leaf->setStyle(RoundedRectStyle{.fill = rgba(1, 1, 1, 1), .softness = 0.0F});
      out.leaf = leaf.get();
      parent->addChild(std::move(leaf));
      return out;
    };
    const auto drawn = [&](Node& root) {
      target.forgetPixels();
      return render(context, target, root);
    };
    const auto few = nested(3, false);
    const auto want = drawn(*few.root);
    TEST_CHECK(alphaAt(want, 5, 5) == 0 && alphaAt(want, 16, 16) == 255);
    TEST_CHECK(drawn(*nested(33, false).root) == want);
    const auto inset = drawn(*nested(4, true).root);
    TEST_CHECK(alphaAt(inset, 5, 5) == 0 && alphaAt(inset, 16, 16) == 255);

    const auto deep = nested(4, false);
    TEST_CHECK(drawn(*deep.root) == want);
    deep.leaf->markPaintDirty({24, 24, 40, 40});
    TEST_CHECK(render(context, target, *deep.root) == want);
    deep.leaf->setStyle(RoundedRectStyle{.fill = rgba(1, 0, 0, 1), .softness = 0.0F});
    deep.root->clearDirty();
    deep.leaf->markPaintDirty({0, 0, 16, 16});
    const auto corner = render(context, target, *deep.root);
    TEST_CHECK(alphaAt(corner, 5, 5) == 0 && alphaAt(corner, 32, 32) == 255);

    // A driver that cannot make the mask (here: a GL error is pending) still gets a frame, cut by the innermost clips.
    const auto inner = drawn(*nested(3, false, 1.0F).root);
    const auto failing = nested(4, false);
    target.forgetPixels();
    glEnable(GL_INVALID_ENUM);
    TEST_CHECK(context.renderScene(target, failing.root.get()));
    std::vector<std::uint8_t> fallback(kSize * kSize * 4);
    TEST_CHECK(context.readPixels(target, fallback));
    TEST_CHECK(alphaAt(fallback, 5, 5) == 255 && alphaAt(fallback, 32, 32) == 255);
    TEST_CHECK(fallback == inner);
    TEST_CHECK(alphaAt(fallback, 70, 70) == 0);
    TEST_CHECK(alphaAt(want, 58, 5) == 0 && alphaAt(fallback, 58, 5) == 255);
    failing.root->clearDirty();
    TEST_CHECK(!context.renderScene(target, failing.root.get()));
    const auto other = nested(4, false);
    second.forgetPixels();
    TEST_CHECK(render(context, second, *other.root) == inner);
    // The idle sweep releases layer/mask resources without forgetting the target's existing pixels.
    TEST_CHECK(context.makeCurrent(target));
    context.backend().releaseLayer();
    failing.leaf->markPaintDirty({0, 0, 16, 16});
    const auto recovered = render(context, target, *failing.root);
    std::println(stderr, "mask retry: dirty corner={}, untouched corner={}, expected={}/{}",
                 alphaAt(recovered, 5, 5), alphaAt(recovered, 58, 5), alphaAt(want, 5, 5), alphaAt(want, 58, 5));
    TEST_CHECK(alphaAt(recovered, 5, 5) == 0);
    TEST_CHECK(recovered == want);
    other.leaf->markPaintDirty({48, 0, 64, 16});
    TEST_CHECK(render(context, second, *other.root) == want);
    // Releasing healthy caches does not force another frame.
    context.backend().releaseLayer();
    TEST_CHECK(!context.renderScene(target, failing.root.get()));
    // The recovery itself is sufficient damage, even when the next render has no scene edits.
    target.forgetPixels();
    glEnable(GL_INVALID_ENUM);
    TEST_CHECK(render(context, target, *failing.root) == inner);
    context.backend().releaseLayer();
    TEST_CHECK(context.renderScene(target, failing.root.get()));
    const auto idleRetry = [&] {
      std::vector<std::uint8_t> pixels(kSize * kSize * 4);
      TEST_CHECK(context.readPixels(target, pixels));
      return pixels;
    }();
    TEST_CHECK(idleRetry == want);
  }

  // A picture drawn as a plain copy looks as the image shader draws it. The monochrome tint changes no pixel of a white
  // picture and forces that shader.
  void checkPlainImages(RenderContext& context, RenderTarget& target) {
    TEST_CHECK(context.makeCurrent(target));
    auto& textures = context.textureManager();
    const std::array<std::uint8_t, 4> white{255, 255, 255, 255};
    auto texture = textures.loadFromRgba(white.data(), 1, 1);
    TEST_CHECK(texture.valid());
    struct Case {
      float x, y, sx, sy;
      std::array<float, 4> uv;
    };
    const std::array<Case, 6> cases{{
        {20.0F, 20.0F, 1.0F, 1.0F, {0.0F, 0.0F, 1.0F, 1.0F}},
        {20.0F, 20.0F, 0.5F, 2.0F, {0.0F, 0.0F, 1.0F, 1.0F}},
        {20.0F, 20.0F, 1.0F, 0.5F, {0.0F, 0.0F, 1.0F, 1.0F}},
        {20.0F, 20.0F, 1.0F, 1.0F, {0.0F, 1.0F, 1.0F, -1.0F}},
        {20.0F, 20.0F, 1.0F, 1.0F, {0.0F, 1.25F, 1.0F, -1.0F}},
        {20.0F, 20.0F, 1.0F, 1.0F, {0.0F, 0.75F, 1.0F, -1.0F}},
    }};
    for (bool premultiplied : {false, true}) {
      for (const auto& test : cases) {
        Node root;
        root.setSize(kSize, kSize);
        auto image = std::make_unique<ImageNode>();
        image->setTextureId(texture.id);
        image->setTextureSize(1, 1);
        image->setSize(80.0F, 40.0F);
        image->setPosition(test.x, test.y);
        image->setTransformOrigin(0.0F, 0.0F);
        image->setScale(test.sx, test.sy);
        image->setUvRect(test.uv);
        image->setPremultiplied(premultiplied);
        image->setAlphaMaskTint(true);
        auto* item = image.get();
        root.addChild(std::move(image));
        target.forgetPixels();
        const auto fast = render(context, target, root);
        item->setMonochromeTint(true);
        const auto partial = render(context, target, root);
        target.forgetPixels();
        const auto direct = render(context, target, root);
        TEST_CHECK(fast == direct);
        TEST_CHECK(partial == direct);
      }
    }
    textures.unload(texture);
  }

  // A stretched or strongly shrunk rect looks as the rect shader draws it. A dash without a border changes no pixel and
  // forces that shader.
  void checkStretchedRects(RenderContext& context, RenderTarget& target) {
    struct Case {
      float x, y, w, h, sx, sy;
      Radii radii;
    };
    const std::array<Case, 4> cases{{
        {9.0F, 29.0F, 9.5F, 39.0F, 2.0F, 1.0F, Radii(0.0F)},
        {6.3F, 11.3F, 17750.0F, 360.0F, 0.004F, 0.1F, Radii(0.0F, 0.0F, 0.1F, 8.0F)},
        {20.009F, 25.3F, 190.0F, 7400.0F, 0.1F, 0.01F, Radii(4.0F, 0.1F, 4.0F, 8.0F)},
        {37.009F, 9.3F, 100.0F, 19000.0F, 0.1F, 0.004F, Radii(4.0F, 0.1F, 4.0F, 1.0F)},
    }};
    for (const auto& test : cases) {
      Node root;
      root.setSize(kSize, kSize);
      auto rect = std::make_unique<RectNode>();
      rect->setPosition(test.x, test.y);
      rect->setSize(test.w, test.h);
      rect->setTransformOrigin(0.0F, 0.0F);
      rect->setScale(test.sx, test.sy);
      RoundedRectStyle style{.fill = rgba(1, 1, 1, 1), .radius = test.radii, .softness = 0.0F};
      rect->setStyle(style);
      auto* item = rect.get();
      root.addChild(std::move(rect));
      target.forgetPixels();
      const auto fast = render(context, target, root);
      style.borderDash = 1.0F;
      item->setStyle(style);
      const auto partial = render(context, target, root);
      target.forgetPixels();
      const auto direct = render(context, target, root);
      for (std::size_t i = 0; i < direct.size(); ++i) {
        TEST_CHECK(std::abs(int{fast[i]} - int{direct[i]}) <= 1);
        TEST_CHECK(std::abs(int{partial[i]} - int{direct[i]}) <= 1);
      }
    }
  }

  // A card that grows from nothing or shrinks to it leaves no pixel behind.
  void checkCollapsedRect(RenderContext& context, RenderTarget& partial, RenderTarget& full) {
    Node empty;
    empty.setSize(kSize, kSize);
    full.forgetPixels();
    const auto transparent = render(context, full, empty);
    for (const auto& [sx, sy] : {std::pair{0.004F, 0.004F}, std::pair{0.004F, 1.0F}, std::pair{1.0F, 0.004F}}) {
      Node root;
      root.setSize(kSize, kSize);
      auto rect = std::make_unique<RectNode>();
      rect->setPosition(0.05F, 0.05F);
      rect->setSize(64.0F, 64.0F);
      rect->setTransformOrigin(0.0F, 0.0F);
      rect->setStyle(RoundedRectStyle{.fill = rgba(1, 0, 0, 1), .radius = Radii(4.0F), .softness = 0.0F});
      RectNode* item = rect.get();
      root.addChild(std::move(rect));
      partial.forgetPixels();
      const auto before = render(context, partial, root);
      TEST_CHECK(before != transparent);
      item->setScale(sx, sy);
      TEST_CHECK(render(context, partial, root) == transparent);
      full.forgetPixels();
      TEST_CHECK(render(context, full, root) == transparent);
      item->setScale(1.0F);
      const auto after = render(context, partial, root);
      for (std::size_t i = 0; i < before.size(); ++i) {
        TEST_CHECK(std::abs(int{after[i]} - int{before[i]}) <= 1); // a repainted edge may round once more
      }
    }
  }

  // The same seed and edit count always give the same scene.
  std::unique_ptr<Scene> makeScene(int seed, int edits) {
    std::mt19937 rng(static_cast<std::uint32_t>(seed));
    auto scene = std::make_unique<Scene>();
    build(rng, *scene);
    for (int i = 0; i < edits; ++i) {
      edit(rng, *scene);
    }
    return scene;
  }

} // namespace

TEST_MAIN(render_occlusion) {
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  // A new target resets GPU resources and damages every node: both targets live for the whole run.
  RenderTarget partial;
  prepare(context, partial);
  RenderTarget full;
  prepare(context, full);

  checkRoundedOccluder(context, partial, full);
  checkDeepRoundedClips(context, partial, full);
  checkPlainImages(context, full);
  checkStretchedRects(context, full);
  checkCollapsedRect(context, partial, full);

  std::unique_ptr<Scene> reference;
  std::unique_ptr<Scene> current;
  for (int seed = 0; seed < kSeeds; ++seed) {
    std::mt19937 rng(static_cast<std::uint32_t>(seed));
    auto fresh = std::make_unique<Scene>();
    build(rng, *fresh);
    current = std::move(fresh);
    Scene& scene = *current;
    partial.forgetPixels(); // as Surface::setSceneRoot does for a new root
    if (seed % 2 == 1) {
      scene.root.clearDirty(); // as Surface does while it holds the first frame for a picture
    }
    render(context, partial, scene.root);
    for (int step = 0; step < kEdits; ++step) {
      edit(rng, scene);
      const std::vector<std::uint8_t> got = render(context, partial, scene.root);
      std::unique_ptr<Scene> next = makeScene(seed, step + 1);
      full.forgetPixels();
      const std::vector<std::uint8_t> want = render(context, full, next->root);
      reference = std::move(next);
      for (std::size_t i = 0; i < got.size(); ++i) {
        const int off = std::abs(int{got[i]} - int{want[i]});
        if (off > 1 && off > tolerance(scene, i / 4)) {
          const std::size_t px = i / 4;
          std::println(stderr, "seed {} edit {}: pixel {},{} channel {}: damage repaint {} vs full {}", seed, step,
                       px % kSize, px / kSize, i % 4, got[i], want[i]);
          TEST_CHECK(false);
        }
      }
    }
  }

  partial.destroy();
  full.destroy();
  context.cleanup();
  shared.cleanup();
  return 0;
}
