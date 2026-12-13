// A removed row closes its gap from the first frame, so the rows below never wait for its fade.
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "tests/test_check.h"
#include "ui/controls/selection_list.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>

std::unique_ptr<TextureManager> createDefaultTextureManager() { return nullptr; }

namespace {

  class StubRenderer : public Renderer {
  public:
    TextMetrics measureText(std::string_view, float fontSize, const TextFont&, float, int, TextAlign, TextEllipsize, bool)
        override {
      return TextMetrics{.bottom = fontSize};
    }
    TextMetrics measureFont(float fontSize, const TextFont&) override { return TextMetrics{.bottom = fontSize}; }
    void measureTextCursorStops(
        std::string_view, float, const std::vector<std::size_t>&, std::vector<float>&, const TextFont&
    ) override {}
    void measureTextCursorStopsWrapped(
        std::string_view, float, const std::vector<std::size_t>&, float, std::vector<TextCursorStop>&, const TextFont&
    ) override {}
    TextMetrics measureGlyph(char32_t, float fontSize) override { return TextMetrics{.bottom = fontSize}; }
    TextureManager& textureManager() override { std::abort(); }
    [[nodiscard]] float renderScale() const noexcept override { return 1.0F; }
  };

  Flex* addRow(SelectionList& list) {
    auto row = std::make_unique<Flex>();
    row->setMinHeight(48.0F);
    auto* raw = row.get();
    list.addChild(std::move(row));
    return raw;
  }

  // A row whose height is its content's, so a removal closes it over frames.
  Flex* addContentRow(SelectionList& list) {
    auto row = std::make_unique<Flex>();
    auto content = std::make_unique<Flex>();
    content->setMinHeight(48.0F);
    row->addChild(std::move(content));
    auto* raw = row.get();
    list.addChild(std::move(row));
    return raw;
  }

  void rowsBelowMoveOnTheFirstFrames(StubRenderer& renderer) {
    MotionService::instance().setEnabled(true);
    MotionService::instance().setSpeed(1.0F);
    AnimationManager animations;
    SelectionList list(1.0F);
    list.setAnimationManager(&animations);
    auto* first = addRow(list);
    addRow(list);
    auto* third = addRow(list);
    list.setSize(240.0F, 400.0F);
    list.layout(renderer);
    const float start = third->y();

    bool freed = false;
    list.removeAnimated(first, [&freed] { freed = true; });
    const auto t0 = std::chrono::steady_clock::now();
    for (int frame = 1; frame <= 3; ++frame) {
      animations.tickAt(t0 + std::chrono::milliseconds(16 * frame));
      list.layout(renderer);
    }
    TEST_CHECK(third->y() < start - 8.0F);

    for (int frame = 4; frame <= 120 && !freed; ++frame) {
      animations.tickAt(t0 + std::chrono::milliseconds(16 * frame));
      list.layout(renderer);
    }
    TEST_CHECK(freed);
    TEST_CHECK(third->y() == start - 48.0F);
  }

  // Rows above the target close while the tint travels to it: the tint rests on the target, not where it was.
  void tintFollowsATargetThatMoves(StubRenderer& renderer, int selectAt) {
    MotionService::instance().setEnabled(true);
    MotionService::instance().setSpeed(1.0F);
    AnimationManager animations;
    SelectionList list(1.0F);
    list.setAnimationManager(&animations);
    auto* first = addContentRow(list);
    auto* second = addContentRow(list);
    auto* third = addContentRow(list);
    auto* fourth = addContentRow(list);
    list.setSize(240.0F, 400.0F);
    list.setSelected(fourth, false);
    list.layout(renderer);
    list.clearDirty();

    list.removeAnimated(first, {});
    list.removeAnimated(second, {});
    const auto t0 = std::chrono::steady_clock::now();
    for (int frame = 0; frame <= 240; ++frame) {
      if (frame == selectAt) {
        list.setSelected(third, true);
      }
      animations.tickAt(t0 + std::chrono::milliseconds(16 * frame));
      if (list.layoutDirty()) {
        list.layout(renderer);
        list.clearDirty();
      }
    }
    const Node* tint = list.children().front().get();
    TEST_CHECK(third->y() == 0.0F);
    TEST_CHECK(std::abs(tint->y() - third->y()) < 0.5F);
    TEST_CHECK(std::abs(tint->height() - third->height()) < 0.5F);
  }

} // namespace

int main() {
  StubRenderer renderer;
  rowsBelowMoveOnTheFirstFrames(renderer);
  for (const int selectAt : {0, 4, 8, 12, 16}) {
    tintFollowsATargetThatMoves(renderer, selectAt);
  }
  return EXIT_SUCCESS;
}
