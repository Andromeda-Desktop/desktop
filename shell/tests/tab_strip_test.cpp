// Tabs that open, close, move and resize at random, also while others still travel. In every frame a change by itself moves
// no tab, tabs never overlap once they rest, and each ends where the layout puts it.
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "tests/test_check.h"
#include "ui/files/tab_strip.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <random>
#include <vector>

namespace {

  class StubRenderer final : public Renderer {
  public:
    TextMetrics measureText(std::string_view, float, const TextFont&, float, int, TextAlign, TextEllipsize, bool) override {
      return {};
    }
    TextMetrics measureGlyph(char32_t, float) override { return {}; }
    TextMetrics measureFont(float, const TextFont&) override { return {}; }
    void measureTextCursorStops(
        std::string_view, float, const std::vector<std::size_t>&, std::vector<float>&, const TextFont&
    ) override {}
    void measureTextCursorStopsWrapped(
        std::string_view, float, const std::vector<std::size_t>&, float, std::vector<TextCursorStop>&, const TextFont&
    ) override {}
    TextureManager& textureManager() override { std::abort(); }
    [[nodiscard]] float renderScale() const noexcept override { return 1.0F; }
  };

  // Asks for a layout each time it is placed, as a label does whose text fits another width.
  class Content final : public Flex {
  protected:
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      Flex::doArrange(renderer, rect);
      markLayoutDirty();
    }
  };

} // namespace

int main() {
  StubRenderer renderer;
  AnimationManager animations;
  TabStrip strip;
  strip.setDirection(FlexDirection::Horizontal);
  strip.setGap(4.0F);
  strip.setPadding(4.0F, 8.0F);
  strip.setAnimationManager(&animations);
  std::map<std::uint64_t, Node*> nodes;
  std::vector<std::uint64_t> tabs{1, 2};
  float width = 800.0F;
  float most = 0.0F; // a tab's maximum width; 0 is none
  const auto build = [&](std::uint64_t current) {
    strip.begin(1.0F);
    nodes.clear();
    for (const std::uint64_t id : tabs) {
      auto tab = std::make_unique<Flex>();
      tab->setMinHeight(32.0F);
      tab->setFlexGrow(1.0F);
      tab->setMaxWidth(most);
      auto content = std::make_unique<Content>();
      content->setMinWidth(40.0F);
      tab->addChild(std::move(content));
      nodes[id] = tab.get();
      strip.addTab(id, std::move(tab), id == current);
    }
    strip.built();
  };
  const auto layout = [&] { strip.arrange(renderer, LayoutRect{.x = 0.0F, .y = 0.0F, .width = width, .height = 40.0F}); };
  // The layout puts each tab on a whole pixel.
  const auto resting = [&] {
    float edge = 8.0F;
    for (const std::uint64_t id : tabs) {
      const auto [left, right] = strip.restOf(nodes[id]);
      TEST_CHECK(std::abs(left - edge) <= 1.0F && right > left);
      edge = right + 4.0F;
    }
    TEST_CHECK(std::abs(edge - 4.0F - (width - 8.0F)) <= 1.0F);
  };
  build(1);
  layout();
  resting();
  TEST_CHECK(nodes[1]->x() == 8.0F); // the first tabs are there at once

  std::mt19937 random(11);
  std::uint64_t last = 2;
  auto clock = std::chrono::steady_clock::now();
  const auto step = [&](int ms) {
    clock += std::chrono::milliseconds(ms);
    animations.tickAt(clock);
    strip.layoutLocalPending(renderer);
    // A closing tab, too, stays inside the strip. Only tabs clip.
    for (const auto& child : strip.children()) {
      TEST_CHECK(!child->clipChildren() || child->width() == 0.0F || child->x() + child->width() <= width);
    }
  };
  for (int round = 0; round < 3000; ++round) {
    std::map<std::uint64_t, float> shown;
    for (const std::uint64_t id : tabs) {
      shown[id] = nodes[id]->x();
    }
    const auto event = random() % 8;
    const std::size_t at = random() % tabs.size();
    if (event == 0 && tabs.size() < 9) {
      tabs.insert(tabs.begin() + static_cast<std::ptrdiff_t>(at) + 1, ++last);
    } else if (event == 1 && tabs.size() > 1) {
      tabs.erase(tabs.begin() + static_cast<std::ptrdiff_t>(at));
    } else if (event == 2) {
      std::swap(tabs[at], tabs.back());
    } else if (event == 3) {
      width = 500.0F + static_cast<float>(random() % 600);
      layout();
      resting();
      for (const std::uint64_t id : tabs) {
        TEST_CHECK(nodes[id]->x() == strip.restOf(nodes[id]).first); // a resize shows no motion
      }
      continue;
    } else {
      step(static_cast<int>(random() % 60));
      continue;
    }
    build(tabs[random() % tabs.size()]);
    layout();
    resting();
    for (const std::uint64_t id : tabs) {
      TEST_CHECK(!shown.contains(id) || std::abs(nodes[id]->x() - shown[id]) < 0.01F);
    }
  }
  for (int i = 0; i < 200; ++i) {
    step(16);
  }
  for (const std::uint64_t id : tabs) {
    const auto [left, right] = strip.restOf(nodes[id]);
    TEST_CHECK(nodes[id]->x() == left && nodes[id]->width() == right - left && nodes[id]->opacity() == 1.0F);
  }
  TEST_CHECK(!animations.hasActive());

  // With a maximum a lone tab keeps it, and a second one opens beside it and leaves it where it is.
  most = 240.0F;
  width = 800.0F;
  strip.begin(1.0F);
  strip.forget();
  tabs = {1};
  build(1);
  layout();
  TEST_CHECK(strip.restOf(nodes[1]) == std::pair(8.0F, 248.0F));
  tabs = {1, 2};
  build(2);
  layout();
  TEST_CHECK(strip.restOf(nodes[1]) == std::pair(8.0F, 248.0F));
  TEST_CHECK(strip.restOf(nodes[2]) == std::pair(252.0F, 492.0F));
  return 0;
}
