#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/core/texture_manager.h"
#include "render/scene/image_node.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"

#include <GLES2/gl2.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
  void require(bool condition, const char* message) {
    if (!condition) {
      throw std::runtime_error(message);
    }
  }

  RectNode* rect(Node& parent, float x, float y, float w, float h, Color color, float radius = 0.0F) {
    auto child = std::make_unique<RectNode>();
    child->setPosition(x, y);
    child->setSize(w, h);
    RoundedRectStyle style;
    style.fill = color;
    style.radius = Radii{radius};
    child->setStyle(style);
    return static_cast<RectNode*>(parent.addChild(std::move(child)));
  }

  void alpha(RectNode& node, float value) {
    auto style = node.style();
    style.fill.a = value;
    node.setStyle(style);
  }

  struct Scene {
    Node root;
    Node* panel = nullptr;
    Node* inner = nullptr;
    Node* other = nullptr;
    Node* pictures = nullptr;
    RectNode* active = nullptr;
    RectNode* top = nullptr;
    RectNode* moving = nullptr;
    ImageNode* image = nullptr;

    explicit Scene(TextureHandle texture) {
      root.setSize(117, 89);
      rect(root, 0, 0, 117, 89, {0.13F, 0.18F, 0.22F, 1});
      auto p = std::make_unique<Node>();
      p->setPosition(7, 9);
      p->setSize(78, 58);
      p->setClipRadii({9, 3, 8, 5});
      panel = root.addChild(std::move(p));
      auto nested = std::make_unique<Node>();
      nested->setPosition(3, 2);
      nested->setSize(69, 49);
      nested->setClipRadii({3, 8, 4, 6});
      inner = panel->addChild(std::move(nested));
      active = rect(*inner, 0, 0, 64, 44, {0.2F, 0.6F, 0.5F, 0.2F}, 6);
      moving = rect(*inner, 14, 9, 36, 22, {0.85F, 0.22F, 0.1F, 0.8F}, 3);

      auto photos = std::make_unique<Node>();
      photos->setPosition(2, 3);
      photos->setSize(60, 43);
      pictures = inner->addChild(std::move(photos));
      auto picture = std::make_unique<ImageNode>();
      picture->setTextureId(texture.id);
      picture->setTextureSize(texture.width, texture.height);
      picture->setPosition(4.25F, 4.5F);
      picture->setSize(43.5F, 30.0F);
      picture->setRadius(4.0F);
      picture->setBorder({0.2F, 0.1F, 0.5F, 0.5F}, 0.5F);
      picture->setFitMode(ImageFitMode::Contain);
      image = static_cast<ImageNode*>(pictures->addChild(std::move(picture)));

      auto o = std::make_unique<Node>();
      o->setPosition(44, 25);
      o->setSize(65, 58);
      o->setClipRadii({4, 7, 3, 8});
      other = root.addChild(std::move(o));
      top = rect(*other, 4, 4, 52, 45, {0.4F, 0.3F, 0.7F, 1}, 5);
    }

    void step(int frame) {
      switch (frame % 23) {
      case 0:
        alpha(*active, 1.0F); // first eligible material in previously translucent subtree
        break;
      case 1:
        moving->setPosition(19.25F, 13.5F);
        break;
      case 2:
        alpha(*active, 0.32F);
        break;
      case 3:
        top->setOpacity(0.51F);
        break;
      case 4:
        top->setOpacity(1.0F);
        break;
      case 5:
        panel->setRotation(0.06F);
        break;
      case 6:
        panel->setRotation(0.0F);
        panel->setScale(-1.0F, 1.0F);
        break;
      case 7:
        panel->setScale(1.0F);
        inner->setClipRadii({7, 2, 5, 9});
        break;
      case 8:
        inner->setEdgeFade(3.0F, 9.0F, true);
        break;
      case 9:
        inner->setEdgeFade(0.0F, 0.0F, true);
        break;
      case 10: {
        auto style = active->style();
        style.fill.a = 1.0F;
        style.invertFill = true;
        active->setStyle(style);
        break;
      }
      case 11: {
        auto style = active->style();
        style.invertFill = false;
        style.logicalInset.left = 2.0F;
        active->setStyle(style);
        break;
      }
      case 12: {
        auto style = active->style();
        style.logicalInset = {};
        style.fillMode = FillMode::Solid;
        active->setStyle(style);
        break;
      }
      case 13: {
        auto* from = moving->parent();
        auto held = from->removeChild(moving);
        (from == inner ? other : inner)->insertChildAt(0, std::move(held));
        break;
      }
      case 14:
        other->setZIndex(-1);
        break;
      case 15:
        other->setZIndex(0);
        top->setVisible(false);
        break;
      case 16:
        top->setVisible(true);
        image->setOpacity(0.4F);
        break;
      case 17:
        image->setOpacity(1.0F);
        image->setRadius(8.0F);
        image->setFitMode(ImageFitMode::Cover);
        break;
      case 18:
        image->setFitMode(ImageFitMode::Contain);
        image->setPremultiplied(true);
        break;
      case 19:
        image->setPremultiplied(false);
        image->setBorder({0.9F, 0.1F, 0.2F, 0.8F}, 1.0F);
        break;
      case 20:
        pictures->setVisible(false);
        break;
      case 21:
        pictures->setVisible(true);
        moving->setZIndex(2);
        break;
      case 22:
        moving->setZIndex(0);
        active->setOpacity(0.65F);
        break;
      }
      // Force a small changed leaf on every round, including later repetitions of identical property values.
      image->setTranslation(static_cast<float>(frame % 3) * 0.25F, 0.0F);
    }
  };

  void setupTarget(RenderTarget& target, RenderContext& context, float scale) {
    target.createOffscreen(context);
    target.setContentScale(scale);
    target.setLogicalSize(117, 89);
    target.resize(static_cast<std::uint32_t>(std::lround(117.0F * scale)),
                  static_cast<std::uint32_t>(std::lround(89.0F * scale)));
    require(target.isReady(), "offscreen target unavailable");
  }
} // namespace

int main(int argc, char** argv) {
  const bool requireHd520 = argc == 2 && std::string_view(argv[1]) == "--require-hd520";
  GlSharedContext shared;
  try {
    shared.initializeSurfaceless();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s: surfaceless EGL unavailable (%s)\n", requireHd520 ? "FAIL" : "SKIP", e.what());
    return requireHd520 ? 1 : 77;
  }
  try {
    RenderContext context;
    context.initialize(shared);
    RenderTarget probe;
    setupTarget(probe, context, 1.0F);
    require(context.makeCurrent(probe), "could not make offscreen rendering context current");
    const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    require(renderer != nullptr, "no GL renderer information");
    std::printf("GL renderer: %s\n", renderer);
    const std::string_view name(renderer);
    if (requireHd520) {
      require(name.find("Intel") != name.npos
                  && (name.find("520") != name.npos || name.find("SKL") != name.npos),
              "HD520 not selected");
    }
    std::array<std::uint8_t, 16 * 16 * 4> rgba{};
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
      rgba[i] = static_cast<std::uint8_t>(i);
      rgba[i + 1] = static_cast<std::uint8_t>(i * 5);
      rgba[i + 2] = static_cast<std::uint8_t>(255 - (i % 256));
      rgba[i + 3] = static_cast<std::uint8_t>(48 + (i % 200));
    }
    auto texture = context.textureManager().loadFromRgba(rgba.data(), 16, 16);
    require(texture.valid(), "texture creation failed");
    int frames = 0;
    unsigned mismatches = 0;
    std::ofstream dump;
    if (const char* path = std::getenv("ANDROMEDA_TEST_OCCLUSION_DUMP"); path != nullptr) {
      dump.open(path, std::ios::binary | std::ios::trunc);
      require(dump.is_open(), "diagnostic raw framebuffer dump could not be opened");
    }
    for (float scale : {1.0F, 1.25F, 1.5F}) {
      RenderTarget partial, full;
      setupTarget(partial, context, scale);
      setupTarget(full, context, scale);
      Scene p(texture), f(texture);
      std::vector<std::uint8_t> a(static_cast<std::size_t>(partial.bufferWidth()) * partial.bufferHeight() * 4);
      std::vector<std::uint8_t> b(a.size());
      unsigned smallDamageFrames = 0;
      for (int frame = 0; frame < 46; ++frame) {
        p.step(frame);
        f.step(frame);
        p.root.layout(partial.renderer());
        f.root.layout(full.renderer());
        if (frame > 0) {
          require(context.backend().bufferAge(partial) == 1, "offscreen history must retain the previous frame");
        }
        const bool drawn = context.renderScene(partial, &p.root);
        if (frame == 0) {
          require(drawn, "first partial frame not drawn");
        }
        if (drawn && frame > 0) {
          const auto latest = partial.damageHistory().regionFor(2, DamageRegion{});
          require(latest.has_value(), "partial history missing its latest damage");
          float area = 0.0F;
          for (const auto& damage : latest->rects()) {
            area += damage.area();
          }
          if (area > 0.0F && area < 117.0F * 89.0F) {
            ++smallDamageFrames;
          }
        }
        require(context.readPixels(partial, a), "partial readback failed");
        full.forgetPixels();
        require(context.renderScene(full, &f.root), "full reference not drawn");
        require(context.readPixels(full, b), "full reference readback failed");
        if (dump.is_open()) {
          dump.write(reinterpret_cast<const char*>(a.data()), static_cast<std::streamsize>(a.size()));
          dump.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
          require(dump.good(), "diagnostic raw framebuffer dump failed");
        }
        if (a != b) {
          ++mismatches;
          const auto at = static_cast<std::size_t>(std::distance(a.begin(), std::mismatch(a.begin(), a.end(), b.begin()).first));
          std::size_t different = 0;
          unsigned maxDelta = 0;
          for (std::size_t i = 0; i < a.size(); ++i) {
            if (a[i] != b[i]) {
              ++different;
              maxDelta = std::max(maxDelta, static_cast<unsigned>(std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i]))));
            }
          }
          std::fprintf(stderr, "FAIL framebuffer scale=%f frame=%d byte=%zu partial=%u full=%u differing=%zu max=%u\n",
                       scale, frame, at, static_cast<unsigned>(a[at]), static_cast<unsigned>(b[at]), different, maxDelta);
        }
        // RenderContext records painted bounds; the surface normally clears Node dirtiness after a frame.
        // Without this, the root remains self-dirty forever and the fixture silently repaints the whole scene.
        p.root.clearDirty();
        f.root.clearDirty();
        ++frames;
      }
      require(smallDamageFrames >= 8, "fixture did not exercise enough genuinely partial damage frames");
      std::printf("scale %.2f: %u non-full damage frames\n", scale, smallDamageFrames);
    }
    context.textureManager().unload(texture);
    if (dump.is_open()) {
      dump.close();
      require(!dump.fail(), "diagnostic framebuffer dump close failed");
    }
    if (mismatches != 0) {
      std::fprintf(stderr, "FAIL %u of %d full-vs-partial framebuffer comparisons\n", mismatches, frames);
      return 1;
    }
    std::printf("PASS %d full-vs-partial framebuffer comparisons at three scales\n", frames);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
  }
}
