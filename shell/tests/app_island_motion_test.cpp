// The app's own island changes shape between two apps: the last name leaves while the island is already on its way to
// the next width, the next name comes in behind it, and the island itself is there all along. Turned around halfway,
// nothing jumps. Without an app it closes: it is out of sight before it is out of width, so no empty circle is left.
#include "compositors/compositor_platform.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/node.h"
#include "shell/bar/widgets/active_window_widget.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {

  constexpr float kBarWidth = 800.0F;
  constexpr float kBarHeight = 32.0F;
  constexpr std::chrono::microseconds kFrame{16667};

  // Every app has an icon, at least the key with its letter; this test watches names and widths, so none is drawn.
  class NoTextures final : public TextureManager {
  public:
    TextureHandle loadFromRgba(const std::uint8_t*, int, int, bool) override { return {}; }
    TextureHandle loadFromRaw(const std::uint8_t*, std::size_t, int, int, int, PixmapFormat, bool) override { return {}; }
    TextureHandle loadFromPixels(const std::uint8_t*, int, int, TextureDataFormat, TextureFilter, bool) override {
      return {};
    }
    TextureHandle createEmpty(int, int, TextureDataFormat, TextureFilter) override { return {}; }
    bool replace(TextureHandle&, const std::uint8_t*, int, int, TextureDataFormat, TextureFilter, bool) override {
      return false;
    }
    bool updateSubImage(TextureHandle&, const std::uint8_t*, int, int, int, int, TextureDataFormat) override { return false; }
    TextureHandle importDmabuf(const DmabufImage&) override { return {}; }
    void setFilter(TextureId, TextureFilter) override {}
    int submittedWorkFence() override { return -1; }
    void unload(TextureHandle&) override {}
    void cleanup() override {}
    void abandonGpuResources() noexcept override {}
    void probeExtensions() override {}
  };

  class TextRenderer final : public Renderer {
  public:
    TextMetrics measureText(
        std::string_view text, float fontSize, const TextFont&, float maxWidth, int, TextAlign, TextEllipsize, bool
    ) override {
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
    TextMetrics measureGlyph(char32_t, float fontSize) override { return TextMetrics{.width = fontSize, .bottom = fontSize}; }
    TextureManager& textureManager() override { return m_textures; }
    [[nodiscard]] float renderScale() const noexcept override { return 1.0F; }

  private:
    NoTextures m_textures;
  };

  class IslandWidget final : public ActiveWindowWidget {
  public:
    using ActiveWindowWidget::ActiveWindowWidget;
    std::optional<ActiveToplevel> front;

  protected:
    std::optional<ActiveToplevel> frontWindow() override { return front; }
  };

  // The label that shows `name`, the stronger one when both faces do.
  const Node* named(const Node& node, std::string_view name) {
    const Node* found = nullptr;
    for (const auto& child : node.children()) {
      const auto* label = dynamic_cast<const Label*>(child.get());
      const Node* here = label == nullptr ? named(*child, name) : label->text() == name && label->visible() ? label : nullptr;
      if (here != nullptr && (found == nullptr || here->opacity() > found->opacity())) {
        found = here;
      }
    }
    return found;
  }

  struct Bar {
    TextRenderer renderer;
    AnimationManager animations;
    Flex flex;
    IslandWidget island;
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();

    Node* gapBefore = nullptr; // as the break between two islands: there once the island is, with no gap of its own

    Bar(ConfigService& config, CompositorPlatform& platform)
        : island(config, platform, {.minWidth = 20, .maxWidth = 260, .morphs = true}) {
      flex.setDirection(FlexDirection::Horizontal);
      flex.setGap(8.0F);
      flex.setAnimationManager(&animations);
      auto beside = std::make_unique<Node>();
      beside->setSize(60.0F, kBarHeight);
      flex.addChild(std::move(beside));
      gapBefore = flex.addChild(std::make_unique<Node>());
      gapBefore->setSize(10.0F, kBarHeight);
      flex.setChildGapExcluded(gapBefore, true);
      island.setAnimationManager(&animations);
      island.create();
      flex.addChild(island.releaseRoot());
      show({});
      settle();
    }

    void show(std::string_view name) {
      island.front.reset();
      if (!name.empty()) {
        island.front = ActiveToplevel{.title = std::string(name), .appId = std::string(name), .identifier = std::string(name)};
      }
      layout();
    }
    void layout() {
      island.layout(renderer, kBarWidth, kBarHeight);
      const bool shown = island.root()->visible();
      gapBefore->setVisible(shown);
      gapBefore->setParticipatesInLayout(shown);
      flex.layout(renderer);
      flex.clearDirty();
    }
    void frame() {
      now += kFrame;
      animations.tickAt(now);
      layout();
    }
    void settle() {
      for (int i = 0; i < 600 && animations.hasActive(); ++i) {
        frame();
      }
      TEST_CHECK(!animations.hasActive());
    }
    // Where the middle of the name is, from the end of the break before the island.
    [[nodiscard]] float nameMiddle(std::string_view name) {
      const Node* label = named(*island.root(), name);
      TEST_CHECK(label != nullptr);
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(label, x, y);
      return x + label->width() * label->scale() * 0.5F - gapBefore->x() - gapBefore->width();
    }
    // How much of a name is on the screen.
    [[nodiscard]] float seen(std::string_view name) {
      const Node* label = named(*island.root(), name);
      return label != nullptr ? label->opacity() * island.outerNode()->opacity() : 0.0F;
    }
  };

  void checkMorph(Bar& bar) {
    bar.show("Files");
    bar.settle();
    const float narrow = bar.island.width();
    TEST_CHECK(bar.seen("Files") == 1.0F && narrow > 20.0F);

    bar.show("A longer name");
    TEST_CHECK(bar.seen("Files") > 0.99F); // it leaves from here on; it is not wiped
    TEST_CHECK(std::abs(bar.island.width() - narrow) < 1.0F);
    float width = narrow;
    float last = 1.0F;
    float next = 0.0F;
    int moving = 0;
    int growsWithLastName = 0;
    while (bar.animations.hasActive() && moving < 600) {
      bar.frame();
      TEST_CHECK(bar.island.outerNode()->opacity() == 1.0F && bar.island.root()->visible());
      TEST_CHECK(bar.island.width() >= narrow - 1.0F);
      TEST_CHECK(std::abs(bar.island.width() - width) < 30.0F);
      TEST_CHECK(bar.seen("Files") <= last + 0.001F && bar.seen("A longer name") >= next - 0.001F);
      TEST_CHECK(bar.seen("Files") + bar.seen("A longer name") > 0.3F); // never empty
      growsWithLastName += bar.seen("Files") > 0.0F && bar.island.width() > narrow + 0.5F ? 1 : 0;
      width = bar.island.width();
      last = bar.seen("Files");
      next = bar.seen("A longer name");
      ++moving;
    }
    TEST_CHECK(moving > 15 && growsWithLastName > 1);
    TEST_CHECK(last == 0.0F && next == 1.0F && width > narrow + 20.0F);
  }

  void checkTurn(Bar& bar) {
    // Halfway to another app the user goes to a third one, and back.
    bar.show("Files");
    for (const std::string_view name : {"Notes", "A longer name", "Files"}) {
      for (int i = 0; i < 6; ++i) {
        const float width = bar.island.width();
        bar.frame();
        TEST_CHECK(std::abs(bar.island.width() - width) < 30.0F);
      }
      const float width = bar.island.width();
      bar.show(name);
      TEST_CHECK(std::abs(bar.island.width() - width) < 1.0F);
      TEST_CHECK(bar.island.outerNode()->opacity() == 1.0F);
    }
    bar.settle();
    TEST_CHECK(bar.seen("Files") == 1.0F && bar.seen("Notes") == 0.0F && bar.seen("A longer name") == 0.0F);
  }

  void checkClose(Bar& bar) {
    const float full = bar.island.width();
    bar.show({});
    TEST_CHECK(bar.island.root()->visible());
    float opacity = 1.0F;
    float widthOutOfSight = 0.0F;
    for (int i = 0; i < 600 && bar.animations.hasActive(); ++i) {
      bar.frame();
      if (!bar.island.root()->visible()) {
        break;
      }
      TEST_CHECK(bar.island.outerNode()->opacity() <= opacity + 0.001F);
      opacity = bar.island.outerNode()->opacity();
      if (opacity == 0.0F && widthOutOfSight == 0.0F) {
        widthOutOfSight = bar.island.width();
      }
    }
    bar.settle();
    TEST_CHECK(!bar.island.root()->visible() && bar.island.width() == 0.0F);
    TEST_CHECK(opacity < 0.05F && widthOutOfSight < full);

    // It opens again from nothing: the name comes once there is room for it.
    bar.show("Files");
    TEST_CHECK(bar.island.outerNode()->opacity() < 0.05F);
    float before = 0.0F;
    while (bar.seen("Files") == 0.0F && bar.animations.hasActive()) {
      before = bar.island.width();
      bar.frame();
    }
    TEST_CHECK(before > full * 0.2F);
    // The name stands where it will stay, and the island ends at the width it has at rest.
    const float middle = bar.nameMiddle("Files");
    float width = 0.0F;
    while (bar.animations.hasActive()) {
      width = bar.island.width();
      bar.frame();
      TEST_CHECK(std::abs(bar.nameMiddle("Files") - middle) < 0.5F);
    }
    TEST_CHECK(std::abs(bar.island.width() - width) < 1.0F);
    TEST_CHECK(std::abs(bar.island.width() - full) < 1.0F && bar.seen("Files") == 1.0F);
    TEST_CHECK(bar.island.outerNode()->opacity() == 1.0F);
  }

  void checkReduced(Bar& bar) {
    MotionService::instance().setReduced(true);
    bar.show("A longer name");
    const float width = bar.island.width();
    bar.settle();
    TEST_CHECK(std::abs(bar.island.width() - width) < 1.0F); // at its width at once, the names fade
    TEST_CHECK(bar.seen("A longer name") == 1.0F && bar.seen("Files") == 0.0F);
    bar.show({});
    bar.settle();
    TEST_CHECK(!bar.island.root()->visible());
    bar.show("Files");
    bar.settle();
    TEST_CHECK(bar.seen("Files") == 1.0F);
    MotionService::instance().setReduced(false);
  }

} // namespace

TEST_MAIN(app_island_motion) {
  const std::string dir =
      (std::filesystem::temp_directory_path() / std::format("andromeda-app-island-motion-{}", ::getpid())).string();
  std::filesystem::create_directories(dir);
  for (const char* var : {"HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME", "XDG_DATA_DIRS", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"}) {
    ::setenv(var, dir.c_str(), 1);
  }
  ::unsetenv("ANDROMEDA_SOCKET");
  ::unsetenv("WAYLAND_DISPLAY");
  {
    ConfigService config;
    ShellWaylandConnection wayland;
    CompositorPlatform platform(wayland);
    MotionService::instance().setEnabled(true);
    Bar bar(config, platform);
    checkMorph(bar);
    checkTurn(bar);
    checkClose(bar);
    checkReduced(bar);
  }
  std::filesystem::remove_all(dir);
  return 0;
}
