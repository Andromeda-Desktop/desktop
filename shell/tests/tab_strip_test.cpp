// Tabs that open, close, move and resize at random, also while others still travel. In every frame a change by itself moves
// no tab, tabs never overlap once they rest, and each ends where the layout puts it: as wide as its name, or with too
// little room as wide as every other that has to give way.
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/files/tab_strip.h"

#include <algorithm>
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

TEST_MAIN(tab_strip) {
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
  std::map<std::uint64_t, float> names; // the widths of some names; the others have one of their own
  const auto name = [&](std::uint64_t id) { return names.contains(id) ? names[id] : 40.0F + static_cast<float>(id * 37 % 260); };
  const auto wanted = [&](std::uint64_t id) { return std::min(240.0F, name(id)); };
  const auto build = [&](std::uint64_t current) {
    strip.begin(1.0F);
    nodes.clear();
    for (const std::uint64_t id : tabs) {
      auto tab = std::make_unique<Flex>();
      tab->setMinHeight(32.0F);
      tab->setMaxWidth(240.0F);
      auto content = std::make_unique<Content>();
      content->setMinWidth(name(id));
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
    float widest = 0.0F;
    for (const std::uint64_t id : tabs) {
      const auto [left, right] = strip.restOf(nodes[id]);
      TEST_CHECK(std::abs(left - edge) <= 1.0F && right > left);
      edge = right + 4.0F;
      widest = std::max(widest, right - left);
    }
    const float end = edge - 4.0F;
    TEST_CHECK(end <= width - 8.0F + 1.0F);
    for (const std::uint64_t id : tabs) {
      const auto [left, right] = strip.restOf(nodes[id]);
      const float shown = right - left;
      TEST_CHECK(shown <= wanted(id) + 0.01F);
      // Only a full strip cuts a tab, and only the widest.
      TEST_CHECK(shown >= wanted(id) - 0.01F || (std::abs(end - (width - 8.0F)) <= 1.0F && shown >= widest - 0.01F));
    }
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

  const auto rests = [&](std::uint64_t id, float left, float right) {
    const auto at = strip.restOf(nodes[id]);
    TEST_CHECK(std::abs(at.first - left) <= 0.01F && std::abs(at.second - right) <= 0.01F);
  };
  // A lone tab is as wide as its name, a second one opens beside it and leaves it where it is, and a long name ends at
  // the maximum.
  names = {{1, 90.0F}, {2, 500.0F}, {3, 150.0F}};
  width = 800.0F;
  strip.begin(1.0F);
  strip.forget();
  tabs = {1};
  build(1);
  layout();
  rests(1, 8.0F, 98.0F);
  tabs = {1, 2};
  build(2);
  layout();
  rests(1, 8.0F, 98.0F);
  rests(2, 102.0F, 342.0F);

  // The name of a new tab can come while the tab still grows: it goes on growing to the new width.
  step(16);
  step(16);
  const float grown = nodes[2]->width();
  TEST_CHECK(grown > 0.0F && grown < 200.0F);
  names[2] = 120.0F;
  build(2);
  layout();
  rests(2, 102.0F, 222.0F);
  TEST_CHECK(std::abs(nodes[2]->width() - grown) < 0.01F);
  for (int i = 0; i < 200; ++i) {
    step(16);
  }
  TEST_CHECK(nodes[2]->width() == 120.0F && nodes[2]->opacity() == 1.0F && !animations.hasActive());

  // With too little room the widest tabs give way and a short name stays whole; then all are as wide.
  names[2] = 500.0F;
  tabs = {1, 2, 3};
  width = 344.0F;
  build(1);
  layout();
  rests(1, 8.0F, 98.0F);
  rests(2, 102.0F, 217.0F);
  rests(3, 221.0F, 336.0F);
  width = 204.0F;
  layout();
  rests(1, 8.0F, 68.0F);
  rests(2, 72.0F, 132.0F);
  rests(3, 136.0F, 196.0F);
  return 0;
}
