#include "core/input/input_codes.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "tests/test_main.h"
#include "ui/controls/range_slider.h"
#include "ui/controls/segmented.h"
#include "ui/controls/slider.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  // Fixed advances, wider at the selected weight, so a width change can only come from the weight.
  class StubRenderer final : public Renderer {
  public:
    TextMetrics measureText(
        std::string_view text, float fontSize, const TextFont& font, float, int, TextAlign, TextEllipsize, bool
    ) override {
      const float width = static_cast<float>(text.size()) * (font.weight >= FontWeight::SemiBold ? 11.0F : 10.0F);
      return TextMetrics{.width = width, .right = width, .bottom = fontSize, .lineCount = 1};
    }
    TextMetrics measureFont(float fontSize, const TextFont&) override { return TextMetrics{.bottom = fontSize}; }
    void measureTextCursorStops(
        std::string_view, float, const std::vector<std::size_t>&, std::vector<float>&, const TextFont&
    ) override {}
    void measureTextCursorStopsWrapped(
        std::string_view, float, const std::vector<std::size_t>&, float, std::vector<TextCursorStop>&, const TextFont&
    ) override {}
    TextMetrics measureGlyph(char32_t, float) override { return {}; }
    TextureManager& textureManager() override { std::abort(); }
    [[nodiscard]] float renderScale() const noexcept override { return 1.0F; }
  };

  bool failed = false;

  void expectNear(const char* what, double actual, double expected) {
    if (std::abs(actual - expected) > 0.01) {
      std::fprintf(stderr, "slider_segmented_test: %s: expected %f, got %f\n", what, expected, actual);
      failed = true;
    }
  }

  void sliderKeepsTheGrab(StubRenderer& renderer) {
    Slider slider;
    slider.setRange(0.0, 100.0);
    slider.setValue(50.0);
    slider.setSize(204.0F, 32.0F);
    slider.layout(renderer);
    InputArea& area = *slider.inputArea();
    const float middle = area.width() * 0.5F;
    const float y = area.height() * 0.5F;

    area.dispatchPress(middle + 6.0F, y, BTN_LEFT, true);
    expectNear("a press off the knob's centre", slider.value(), 50.0);
    area.dispatchMotion(middle + 6.0F + 36.0F, y);
    // 200 px of track less one 20 px knob.
    expectNear("a drag moves by the pointer's way", slider.value(), 70.0);
    area.dispatchPress(middle + 42.0F, y, BTN_LEFT, false);

    slider.setValue(0.0);
    area.dispatchPress(12.0F, y, BTN_LEFT, true);
    area.dispatchMotion(12.0F + 9.0F, y);
    expectNear("the first pixels of the travel count", slider.value(), 5.0);
    area.dispatchPress(21.0F, y, BTN_LEFT, false);

    area.dispatchPress(middle, y, BTN_LEFT, true);
    expectNear("a press on the bare track", slider.value(), 50.0);
    area.dispatchPress(middle, y, BTN_LEFT, false);
  }

  // A zoom-like range: steps of equal ratio, so the low factors get as much track as the high ones.
  void sliderStepsByRatio(StubRenderer& renderer) {
    Slider slider;
    slider.setStepRatio(1.25);
    slider.setRange(1.25, 15.0);
    slider.setValue(2.0);
    slider.setSize(204.0F, 32.0F);
    slider.layout(renderer);
    InputArea& area = *slider.inputArea();
    const float y = area.height() * 0.5F;
    expectNear("a stored value off the steps stays", slider.value(), 2.0);

    area.dispatchKey(XKB_KEY_Right, 0, 0, true);
    expectNear("an arrow up multiplies", slider.value(), 2.5);
    area.dispatchKey(XKB_KEY_Left, 0, 0, true);
    area.dispatchKey(XKB_KEY_Left, 0, 0, true);
    expectNear("an arrow down divides", slider.value(), 1.6);

    // 200 px of track less one 20 px knob, the knob's middle 12 px in: a quarter of the travel is 1.25 x 12^0.25 = 2.33.
    area.dispatchPress(12.0F + 45.0F, y, BTN_LEFT, true);
    expectNear("a quarter of the track", slider.value(), 2.441);
    area.dispatchMotion(12.0F + 500.0F, y);
    expectNear("the far end is the maximum", slider.value(), 15.0);
    area.dispatchPress(12.0F + 500.0F, y, BTN_LEFT, false);
  }

  // 0 to 100 in steps of 30: the last stop is the maximum, past the last whole step.
  void sliderReachesTheMaximum(StubRenderer& renderer) {
    Slider slider;
    slider.setRange(0.0, 100.0);
    slider.setStep(30.0);
    slider.setSize(204.0F, 32.0F);
    slider.layout(renderer);
    InputArea& area = *slider.inputArea();
    slider.setValue(100.0);
    expectNear("a stored maximum stays", slider.value(), 100.0);
    slider.setValue(92.0);
    expectNear("a value near the last whole step", slider.value(), 90.0);
    area.dispatchKey(XKB_KEY_Right, 0, 0, true);
    expectNear("an arrow up from the last whole step", slider.value(), 100.0);
    area.dispatchKey(XKB_KEY_Left, 0, 0, true);
    expectNear("an arrow down from the maximum", slider.value(), 90.0);
    area.dispatchKey(XKB_KEY_End, 0, 0, true);
    expectNear("End", slider.value(), 100.0);
    slider.setValue(0.0);
    const float y = area.height() * 0.5F;
    area.dispatchPress(12.0F, y, BTN_LEFT, true);
    area.dispatchMotion(500.0F, y);
    expectNear("a drag past the end", slider.value(), 100.0);
    area.dispatchPress(500.0F, y, BTN_LEFT, false);

    RangeSlider range;
    range.setRange(0.0, 100.0);
    range.setStep(30.0);
    range.setValues(0.0, 100.0);
    expectNear("the high knob at the maximum", range.highValue(), 100.0);
  }

  void selectionKeepsTheWidth(StubRenderer& renderer) {
    Segmented segmented;
    segmented.addOption("Icons");
    segmented.addOption("A longer label");
    segmented.layout(renderer);
    const float before = segmented.width();
    segmented.setSelectedIndex(1);
    segmented.layout(renderer);
    expectNear("the track's width after a selection", segmented.width(), before);
  }

} // namespace

TEST_MAIN(slider_segmented) {
  StubRenderer renderer;
  sliderKeepsTheGrab(renderer);
  sliderStepsByRatio(renderer);
  sliderReachesTheMaximum(renderer);
  selectionKeepsTheWidth(renderer);
  return failed ? 1 : 0;
}
