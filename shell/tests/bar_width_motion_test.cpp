// While the title's width springs, each frame gives the title a width and places what stands beside it: no text is
// measured, no layout of the scene is asked for and the bar's widgets are not updated. The title ends at the width a
// layout gives it, and with reduced motion it takes that width at once.
#include "compositors/compositor_platform.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "shell/bar/widgets/active_window_widget.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <unistd.h>

namespace {

  constexpr float kBarWidth = 800.0F;
  constexpr float kBarHeight = 32.0F;
  constexpr std::chrono::microseconds kFrame{16667};

  class CountingRenderer final : public Renderer {
  public:
    int measured = 0;

    TextMetrics measureText(
        std::string_view text, float fontSize, const TextFont&, float maxWidth, int, TextAlign, TextEllipsize, bool
    ) override {
      ++measured;
      const float full = static_cast<float>(text.size()) * fontSize * 0.5F;
      const float width = maxWidth > 0.0F ? std::min(full, maxWidth) : full;
      return TextMetrics{
          .width = width, .right = width, .top = -fontSize, .bottom = 2.0F, .inkTop = -fontSize, .inkBottom = 2.0F,
          .lineCount = 1
      };
    }
    TextMetrics measureFont(float fontSize, const TextFont&) override {
      return TextMetrics{.top = -fontSize, .bottom = 2.0F};
    }
    void measureTextCursorStops(
        std::string_view, float, const std::vector<std::size_t>&, std::vector<float>&, const TextFont&
    ) override {}
    void measureTextCursorStopsWrapped(
        std::string_view, float, const std::vector<std::size_t>&, float, std::vector<TextCursorStop>&, const TextFont&
    ) override {}
    TextMetrics measureGlyph(char32_t, float fontSize) override {
      ++measured;
      return TextMetrics{.width = fontSize, .bottom = fontSize};
    }
    TextureManager& textureManager() override { std::abort(); }
    [[nodiscard]] float renderScale() const noexcept override { return 1.0F; }
  };

  class TextWidget final : public Widget {
  public:
    void create() override {
      auto label = std::make_unique<Label>();
      label->setText("beside");
      setRoot(std::move(label));
    }

  protected:
    void doLayout(Renderer& renderer, float, float) override { static_cast<Label*>(root())->measure(renderer); }
  };

  // A bar section with the title and, after it, a text that the title pushes along.
  struct Section {
    CountingRenderer renderer;
    AnimationManager animations;
    Flex flex;
    ActiveWindowWidget title;
    TextWidget beside;
    int updates = 0;
    int placements = 0;

    Section(ConfigService& config, CompositorPlatform& platform)
        : title(config, platform, {.minWidth = 20, .maxWidth = 260, .showEmptyLabel = true}) {
      flex.setDirection(FlexDirection::Horizontal);
      flex.setGap(4.0F);
      flex.setAnimationManager(&animations);
      title.setAnimationManager(&animations);
      title.setUpdateCallback([this] { ++updates; });
      title.setPlacementCallback([this] { ++placements; });
      title.create();
      flex.addChild(title.releaseRoot());
      beside.create();
      flex.addChild(beside.releaseRoot());
      title.update(renderer);
      layoutAll();
    }

    void layoutAll() {
      title.layout(renderer, kBarWidth, kBarHeight);
      beside.layout(renderer, kBarWidth, kBarHeight);
      flex.layout(renderer);
      flex.clearDirty();
      updates = 0;
      placements = 0;
      renderer.measured = 0;
    }
  };

} // namespace

TEST_MAIN(bar_width_motion) {
  const std::string dir =
      (std::filesystem::temp_directory_path() / std::format("andromeda-bar-width-motion-{}", ::getpid())).string();
  std::filesystem::create_directories(dir);
  for (const char* var : {"HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"}) {
    ::setenv(var, dir.c_str(), 1);
  }
  ::unsetenv("ANDROMEDA_SOCKET");
  ::unsetenv("WAYLAND_DISPLAY");

  {
    ConfigService config;
    ShellWaylandConnection wayland;
    CompositorPlatform platform(wayland);
    MotionService::instance().setEnabled(true);

    Section section(config, platform);
    const float wide = section.title.width();
    TEST_CHECK(wide > 150.0F);

    TEST_CHECK(section.title.setWidthLimit(100.0F));
    section.layoutAll();
    TEST_CHECK(std::fabs(section.title.width() - wide) < 1.0F); // the spring starts where the title is

    auto now = std::chrono::steady_clock::now();
    int between = 0;
    float previous = section.title.width();
    for (int frame = 0; frame < 240 && section.animations.hasActive(); ++frame) {
      now += kFrame;
      section.animations.tickAt(now);
      if (section.updates > 0) { // the last frame hands over to a layout
        break;
      }
      const float width = section.title.width();
      if (width == previous) {
        continue;
      }
      previous = width;
      ++between;
      TEST_CHECK(section.placements > 0);
      TEST_CHECK(!section.flex.layoutDirty());
      section.flex.layout(section.renderer);
      section.flex.clearDirty();
      TEST_CHECK(section.renderer.measured == 0);
      // The moving width carries the gap to the next widget, which stands on a whole pixel.
      TEST_CHECK(std::fabs(section.beside.outerNode()->x() - section.title.width()) <= 1.0F);
    }
    TEST_CHECK(between > 5);
    section.layoutAll();
    TEST_CHECK(!section.animations.hasActive());
    TEST_CHECK(std::fabs(section.title.width() - 100.0F) < 0.01F);

    MotionService::instance().setReduced(true);
    TEST_CHECK(section.title.setWidthLimit(160.0F));
    section.layoutAll();
    TEST_CHECK(std::fabs(section.title.width() - 160.0F) < 0.01F);
    TEST_CHECK(!section.animations.hasActive());
    MotionService::instance().setReduced(false);
  }

  std::filesystem::remove_all(dir);
  return 0;
}
