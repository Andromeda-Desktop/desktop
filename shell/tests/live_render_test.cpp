// Live wallpapers as the GPU draws them: the first frame is the still, and a frame that repaints only
// what moved is the frame drawn whole. LIVE_PPM_DIR=<dir> writes frames to look at.
#include "render/core/image_file_loader.h"
#include "render/gl_shared_context.h"
#include "render/live/live_svg.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/live_scene_node.h"
#include "render/scene/node.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <GLES2/gl2.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <print>
#include <string>
#include <vector>

namespace {

  std::uint32_t width = 960;
  std::uint32_t height = 600;

  void prepare(RenderContext& context, RenderTarget& target) {
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    target.setLogicalSize(width, height);
    target.resize(width, height);
  }

  std::vector<std::uint8_t> render(RenderContext& context, RenderTarget& target, Node& root) {
    std::vector<std::uint8_t> pixels(std::size_t{width} * height * 4);
    context.renderScene(target, &root);
    root.clearDirty();
    TEST_CHECK(context.readPixels(target, pixels));
    return pixels;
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

  // The mean and the largest difference of a channel.
  struct Difference {
    double mean = 0.0;
    int most = 0;
  };
  Difference compare(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
    TEST_CHECK(a.size() == b.size());
    Difference d;
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (i % 4 != 3) {
        const int off = std::abs(int{a[i]} - int{b[i]});
        d.mean += off;
        d.most = std::max(d.most, off);
      }
    }
    d.mean /= static_cast<double>(a.size() / 4 * 3);
    return d;
  }

} // namespace

TEST_MAIN(live_render) {
  TEST_CHECK(argc == 2);
  if (const char* size = std::getenv("LIVE_SIZE"); size != nullptr) {
    std::sscanf(size, "%ux%u", &width, &height);
  }
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);

  for (const char* test : {"rings", "ribbons"}) { // lines, and pictures that slide
    const auto file = std::filesystem::path(argv[1]) / (std::string(test) + ".svg");
    const std::string name = file.stem().string();
    const auto readFrom = std::chrono::steady_clock::now();
    const auto scene = live::readSvgFile(file, static_cast<int>(width), static_cast<int>(height));
    TEST_CHECK(scene.has_value() && *scene != nullptr);
    const auto readFor = std::chrono::steady_clock::now() - readFrom;
    std::size_t lines = 0;
    for (const live::Part& part : (*scene)->parts) {
      lines += part.lines.size();
    }
    const std::size_t bytes = (*scene)->bytes();

    Node root;
    root.setSize(static_cast<float>(width), static_cast<float>(height));
    auto* node = static_cast<LiveSceneNode*>(root.addChild(std::make_unique<LiveSceneNode>()));
    node->setSize(static_cast<float>(width), static_cast<float>(height));
    node->setScene(*scene);
    TEST_CHECK(node->opaque());

    RenderTarget part;
    RenderTarget whole;
    prepare(context, part);
    prepare(context, whole);
    const auto first = render(context, whole, root);
    dump(first, name + "-0");

    // What a viewer that knows no animation shows.
    const auto still = loadImageFile(file.string(), static_cast<int>(width));
    TEST_CHECK(still.has_value() && still->width == static_cast<int>(width));
    TEST_CHECK(still->height == static_cast<int>(height));
    dump(still->rgba, name + "-still");
    const Difference fromStill = compare(first, still->rgba);
    std::println(
        "{}: {} parts, {} line points, {:.1f} MB, read in {:.0f} ms, off the still by {:.3f} ({} at most)", name,
        (*scene)->parts.size(), lines, static_cast<double>(bytes) / 1048576.0,
        std::chrono::duration<double, std::milli>(readFor).count(), fromStill.mean, fromStill.most
    );
    TEST_CHECK(fromStill.mean < 0.8);

    (void)render(context, part, root);
    double seconds = 0.0;
    double drawn = 0.0;
    int frames = 0;
    double waited = 0.0;
    for (int i = 0; i < 40; ++i) {
      const double wait = node->nextFrameIn(1.0F, 1.0 / 60.0);
      TEST_CHECK(wait >= 1.0 / 60.0 && wait <= 1.0);
      waited += wait;
      seconds += i % 10 == 9 ? 7.0 : wait;
      node->setSeconds(seconds);
      const auto from = std::chrono::steady_clock::now();
      context.renderScene(part, &root);
      glFinish();
      drawn += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
      ++frames;
      std::vector<std::uint8_t> got(std::size_t{width} * height * 4);
      TEST_CHECK(context.readPixels(part, got));
      if (i % 10 == 9 || i < 3) {
        whole.forgetPixels();
        const auto want = render(context, whole, root);
        TEST_CHECK(compare(got, want).most <= 1);
        dump(want, name + "-" + std::to_string(i));
      }
      root.clearDirty();
    }
    std::println("{}: {:.2f} ms a frame, {:.1f} frames a second", name, drawn / frames, frames / waited);
    TEST_CHECK(compare(first, render(context, whole, root)).mean > 0.05);
  }
  return 0;
}
