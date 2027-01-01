// The live wallpapers of our own as the GPU draws them: the first frame is the still that every place without a
// program for them shows, they move from there, and what moves stays bounded for hours.
// LIVE_PPM_DIR=<dir> writes the first frame and one a second for LIVE_SECONDS; LIVE_SIZE=<w>x<h>. With LIVE_STILL=1
// the stills need not match: their new version is the first frame.
#include "core/files/wallpaper_library.h"
#include "render/core/image_file_loader.h"
#include "render/gl_shared_context.h"
#include "render/live/live_art.h"
#include "render/live/sakura.h"
#include "render/live/turning_galaxy.h"
#include "render/live/wind.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/live_art_node.h"
#include "render/scene/node.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <GLES2/gl2.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <print>
#include <string>
#include <vector>

namespace {

  std::uint32_t width = 960;
  std::uint32_t height = 600;

  std::vector<std::uint8_t> render(RenderContext& context, RenderTarget& target, Node& root) {
    std::vector<std::uint8_t> pixels(std::size_t{width} * height * 4);
    context.renderScene(target, &root);
    root.clearDirty();
    TEST_CHECK(context.readPixels(target, pixels));
    return pixels;
  }

  // The last art draw leaves its layers bound; keep their actual GL names to check reclamation before a new upload.
  std::vector<GLuint> boundArtTextures(live::Art::Kind kind) {
    const std::size_t count = kind == live::Art::Kind::Sakura ? std::size_t{live::Sakura::LayerCount}
                                                            : std::size_t{live::TurningGalaxy::LayerCount};
    GLint previous = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &previous);
    std::vector<GLuint> textures;
    for (std::size_t i = 0; i < count; ++i) {
      glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + i));
      GLint texture = 0;
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
      TEST_CHECK(texture != 0 && glIsTexture(static_cast<GLuint>(texture)));
      textures.push_back(static_cast<GLuint>(texture));
    }
    glActiveTexture(static_cast<GLenum>(previous));
    return textures;
  }

  void dump(const std::vector<std::uint8_t>& rgba, const std::string& name) {
    const char* dir = std::getenv("LIVE_PPM_DIR");
    FILE* file = dir != nullptr ? std::fopen((std::string(dir) + "/" + name + ".ppm").c_str(), "wb") : nullptr;
    if (file == nullptr) {
      return;
    }
    std::print(file, "P6\n{} {}\n255\n", width, height);
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
      (void)std::fwrite(&rgba[i], 1, 3, file);
    }
    std::fclose(file);
  }

  double difference(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
    TEST_CHECK(a.size() == b.size());
    double sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
      sum += i % 4 == 3 ? 0 : std::abs(int{a[i]} - int{b[i]});
    }
    return sum / static_cast<double>(a.size() / 4 * 3);
  }

  void testWind() {
    live::Wind wind(10.0);
    double strongest = 0.0;
    double most = 0.0;
    double calm = 0.0;
    for (int i = 0; i < 6 * 3600 * 60; ++i) {
      wind.step();
      const live::Wind::Bend bend = wind.bend(1.2);
      strongest = std::max(strongest, wind.blows());
      most = std::max({most, std::abs(bend.bough), std::abs(bend.twig)});
      calm += std::abs(wind.blows()) < 0.15 ? 1.0 : 0.0;
      TEST_CHECK(std::isfinite(bend.bough) && std::isfinite(bend.twig));
    }
    calm /= 6 * 3600 * 60;
    std::println("wind: {:.2f} at most, wood {:.2f}, calm {:.0f}% of six hours", strongest, most, calm * 100.0);
    TEST_CHECK(strongest > 0.8 && strongest < 2.5 && most < 3.5);
    TEST_CHECK(calm > 0.25 && calm < 0.8);
    TEST_CHECK(live::noise(3.25) == live::noise(3.25) && live::noise(2.0, 0.5) >= 0.0 && live::noise(2.0, 0.5) <= 1.0);
  }

  // What a frame costs the processor beside the calls to the graphics driver.
  double thought(live::Art& art, double from) {
    auto* sakura = dynamic_cast<live::Sakura*>(&art);
    if (sakura == nullptr) {
      return 0.0; // only names the time
    }
    live::Sakura::Frame frame;
    constexpr int kFrames = 300;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 1; i <= kFrames; ++i) {
      sakura->to(from + i / 30.0);
      sakura->frame(static_cast<int>(width), static_cast<int>(height), frame);
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / kFrames;
  }

  // What front() says stands in front is what the GPU draws there, in every frame: the near bough alone in white.
  void testFront(RenderContext& context, const std::string& still) {
    const std::shared_ptr<live::Art> art = live::readArt(still, static_cast<int>(width), static_cast<int>(height));
    auto* sakura = dynamic_cast<live::Sakura*>(art.get());
    TEST_CHECK(sakura != nullptr);
    for (std::size_t i = 0; i < sakura->layers().size(); ++i) {
      std::vector<std::uint8_t>& pixels = sakura->layers()[i].rgba;
      for (std::size_t at = 0; at < pixels.size(); at += 4) {
        const float alpha = i == live::Sakura::Front ? static_cast<float>(pixels[at + 3]) / 255.0F : 0.0F;
        // The layers keep the root of half the light.
        const auto light = static_cast<std::uint8_t>(std::sqrt(alpha / 2.0F) * 255.0F);
        pixels[at] = pixels[at + 1] = pixels[at + 2] = light;
        pixels[at + 3] = static_cast<std::uint8_t>(alpha * 255.0F);
      }
    }
    Node root;
    root.setSize(static_cast<float>(width), static_cast<float>(height));
    auto* node = static_cast<LiveArtNode*>(root.addChild(std::make_unique<LiveArtNode>()));
    node->setSize(static_cast<float>(width), static_cast<float>(height));
    node->setArt(art);
    RenderTarget target;
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    target.setLogicalSize(width, height);
    target.resize(width, height);
    // The part a large clock covers, and pixels of it that both have, or that only one has.
    constexpr int kLeft = 240;
    constexpr int kTop = 60;
    constexpr int kAcross = 480;
    constexpr int kDown = 260;
    const live::Box box{
        .x = kLeft / static_cast<float>(width),
        .y = kTop / static_cast<float>(height),
        .width = kAcross / static_cast<float>(width),
        .height = kDown / static_cast<float>(height),
        .across = kAcross,
        .down = kDown,
    };
    const float shape = static_cast<float>(width) / static_cast<float>(height);
    const auto apart = [&](const std::vector<std::uint8_t>& drawn, const std::vector<std::uint8_t>& front) {
      int only = 0;
      int either = 0;
      for (int y = 0; y < kDown; ++y) {
        for (int x = 0; x < kAcross; ++x) {
          const auto pixel = (static_cast<std::size_t>(y + kTop) * width + static_cast<std::size_t>(x + kLeft)) * 4;
          const bool there = drawn[pixel] > 184; // half the light
          const bool said = front[static_cast<std::size_t>(y * kAcross + x)] > 128;
          only += there != said ? 1 : 0;
          either += there || said ? 1 : 0;
        }
      }
      TEST_CHECK(either > 1000);
      return static_cast<double>(only) / either;
    };
    std::vector<std::uint8_t> rest;
    std::vector<std::uint8_t> front;
    TEST_CHECK(art->front(shape, box, rest));
    double worst = apart(render(context, target, root), rest);
    double stale = 0.0;
    double spent = 0.0;
    constexpr int kFrames = 60;
    for (int i = 1; i <= kFrames; ++i) {
      node->setSeconds(i * 0.7);
      const auto start = std::chrono::steady_clock::now();
      TEST_CHECK(art->front(shape, box, front));
      spent += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
      const auto drawn = render(context, target, root);
      worst = std::max(worst, apart(drawn, front));
      stale = std::max(stale, apart(drawn, rest));
    }
    std::println(
        "front: off the drawn bough by {:.1f}% at most, one that stands still by {:.1f}%; {:.2f} ms", worst * 100.0,
        stale * 100.0, spent / kFrames
    );
    TEST_CHECK(worst < 0.05);
    TEST_CHECK(stale > 3.0 * worst);

    // The still brings the same cut at rest, and says how far it goes from there.
    const auto depth = live::readDepth(still, static_cast<int>(width));
    TEST_CHECK(
        depth.has_value() && depth->picture.width == static_cast<int>(width) && depth->stillWidth > depth->picture.width
    );
    int off = 0;
    for (int y = 0; y < kDown; ++y) {
      for (int x = 0; x < kAcross; ++x) {
        const auto pixel = (static_cast<std::size_t>(y + kTop) * width + static_cast<std::size_t>(x + kLeft)) * 4;
        const bool there = depth->picture.rgba[pixel + 3] > 128;
        off += there != (rest[static_cast<std::size_t>(y * kAcross + x)] > 128) ? 1 : 0;
      }
    }
    TEST_CHECK(off < kAcross * kDown / 200);
  }

} // namespace

TEST_MAIN(live_art) {
  testWind();
  if (const char* size = std::getenv("LIVE_SIZE"); size != nullptr) {
    std::sscanf(size, "%ux%u", &width, &height);
  }
  const char* wanted = std::getenv("LIVE_SECONDS");
  const int seconds = wanted != nullptr ? std::atoi(wanted) : 8;
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);

  for (const auto& path : wallpaper_library::ours()) {
    if (wallpaper_library::isArt(path) && path.parent_path().filename() == "sakura") {
      testFront(context, wallpaper_library::themed(path.string(), true));
      testFront(context, wallpaper_library::themed(path.string(), false));
    } else {
      TEST_CHECK(!live::readDepth(path.string(), 960).has_value());
    }
  }

  int arts = 0;
  for (const auto& path : wallpaper_library::ours()) {
    if (!wallpaper_library::isArt(path)) {
      TEST_CHECK(live::readArt(path.string(), 960, 600) == nullptr);
      continue;
    }
    ++arts;
    for (const bool light : {true, false}) {
      const std::string still = wallpaper_library::themed(path.string(), light);
      if (!light && still == path) {
        continue; // it has no night
      }
      const std::string name = path.parent_path().filename().string() + (light ? "-day" : "-night");
      const auto from = std::chrono::steady_clock::now();
      auto art = live::readArt(still, static_cast<int>(width), static_cast<int>(height));
      TEST_CHECK(art != nullptr);
      const double read = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();

      Node root;
      root.setSize(static_cast<float>(width), static_cast<float>(height));
      auto* node = static_cast<LiveArtNode*>(root.addChild(std::make_unique<LiveArtNode>()));
      node->setSize(static_cast<float>(width), static_cast<float>(height));
      node->setArt(art);
      RenderTarget target;
      target.createOffscreen(context);
      target.setContentScale(1.0F);
      target.setLogicalSize(width, height);
      target.resize(width, height);
      const auto first = render(context, target, root);
      TEST_CHECK(glGetError() == GL_NO_ERROR);
      dump(first, name + "-0");
      const auto textures = boundArtTextures(art->kind());
      context.releaseUnusedCaches();
      TEST_CHECK(std::ranges::all_of(textures, [](GLuint texture) { return glIsTexture(texture); }));
      target.forgetPixels();
      TEST_CHECK(render(context, target, root) == first);
      TEST_CHECK(glGetError() == GL_NO_ERROR);
      if (std::getenv("LIVE_STILL") == nullptr) {
        const auto shown = loadImageFile(still, static_cast<int>(width));
        TEST_CHECK(
            shown.has_value() && shown->width == static_cast<int>(width) && shown->height == static_cast<int>(height)
        );
        const double off = difference(first, shown->rgba);
        std::println("{}: read in {:.0f} ms, off its still by {:.2f}", name, read, off);
        TEST_CHECK(off < 2.0);
      }

      double drawn = 0.0;
      int frames = 0;
      for (int i = 1; i <= seconds * 30; ++i) {
        node->setSeconds(i / 30.0);
        TEST_CHECK(root.paintDirty());
        if (i % 30 == 0) {
          dump(render(context, target, root), name + "-" + std::to_string(i / 30));
        } else if (i % 30 < 6) {
          const auto start = std::chrono::steady_clock::now();
          context.renderScene(target, &root);
          glFinish();
          root.clearDirty();
          drawn += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
          ++frames;
        }
      }
      const double moved = difference(first, render(context, target, root));
      std::println(
          "{}: {:.2f} ms a frame, {:.3f} of it before the driver; moved by {:.2f} in {} s", name, drawn / frames,
          thought(*art, seconds), moved, seconds
      );
      TEST_CHECK(moved > 1.0);
      TEST_CHECK(glGetError() == GL_NO_ERROR);
      // Removing the art leaves no live owner. A fresh load must still show exactly its first pixels.
      std::weak_ptr<const live::Art> oldArt = art;
      node->setArt(nullptr);
      art.reset();
      TEST_CHECK(oldArt.expired());
      context.releaseUnusedCaches();
      TEST_CHECK(std::ranges::none_of(textures, [](GLuint texture) { return glIsTexture(texture); }));
      art = live::readArt(still, static_cast<int>(width), static_cast<int>(height));
      TEST_CHECK(art != nullptr);
      node->setArt(art);
      target.forgetPixels();
      TEST_CHECK(render(context, target, root) == first);
      TEST_CHECK(glGetError() == GL_NO_ERROR);
    }
  }
  TEST_CHECK(arts == 2);
  return 0;
}
