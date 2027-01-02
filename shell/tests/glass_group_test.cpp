#include "core/timer_manager.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "shell/auth/cut_ink.h"
#include "shell/auth/glass_group.h"
#include "shell/lockscreen/clock_shaper.h"
#include "tests/test_check.h"
#include "tests/test_deferred.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  // Asked for nothing: the clocks here draw nothing.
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

  // A filled box in the middle of its rectangle, with the glass's margin round it.
  GlassCoverage boxAt(int x, int y, int width, int height) {
    GlassCoverage mask{.alpha = std::vector<std::uint8_t>(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0),
                       .pixelWidth = width, .pixelHeight = height, .x = x, .y = y, .width = width, .height = height};
    for (int row = kGlassShapeMargin; row < height - kGlassShapeMargin; ++row) {
      std::fill_n(
          mask.alpha.begin() + static_cast<std::ptrdiff_t>(row) * width + kGlassShapeMargin,
          width - 2 * kGlassShapeMargin, std::uint8_t{255}
      );
    }
    return mask;
  }

  std::uint8_t at(const std::vector<std::uint8_t>& plane, const GlassCoverage& box, int x, int y) {
    return plane[static_cast<std::size_t>(y - box.y) * static_cast<std::size_t>(box.pixelWidth) + static_cast<std::size_t>(x - box.x)];
  }

  class Clock final : public GlassClock {
  public:
    explicit Clock(GlassCoverage mask) : m_mask(std::move(mask)) {}
    [[nodiscard]] float clockGlassOpacity() const noexcept override { return 1.0F; }
    [[nodiscard]] GlassCoverage clockGlassMask(Renderer& /*renderer*/) const override { return m_mask; }
    void setClockGlassDrawn(bool drawn) override { glass = drawn; }
    void setClockGlassInk(glass::Ink /*ink*/, bool /*animate*/) override {}

    void set(GlassCoverage mask) { m_mask = std::move(mask); }
    void move(int x, int y) {
      m_mask.x = x;
      m_mask.y = y;
    }

    bool glass = false;

  private:
    GlassCoverage m_mask;
  };

  // Everything stands in front, or nothing does.
  class Front final : public ClockFront {
  public:
    explicit Front(bool all) : m_all(all) {}
    [[nodiscard]] std::optional<std::vector<std::uint8_t>>
    front(const ClockBackdrop& /*backdrop*/, const GlassCoverage& coverage) override {
      return m_all ? std::vector<std::uint8_t>(coverage.alpha.size(), 255) : std::vector<std::uint8_t>{};
    }

  private:
    bool m_all;
  };

  void aClockAloneIsItself(Renderer& renderer) {
    Clock clock(boxAt(100, 50, 80, 60));
    Front none(false);
    GlassGroup group;
    group.set({.clock = &clock, .front = &none}, {});
    const GlassCoverage mask = group.clockGlassMask(renderer);
    TEST_CHECK(mask == clock.clockGlassMask(renderer));
    TEST_CHECK(group.clockGlassShape(mask).pixels == glassShape(mask).pixels);
  }

  void aTextJoinsTheClock(Renderer& renderer) {
    Clock clock(boxAt(100, 50, 80, 60));
    Clock text(boxAt(300, 200, 90, 50));
    Clock ink({});
    Front none(false);
    Front all(true);
    GlassGroup group;
    group.set({.clock = &clock, .front = &none}, {{.clock = &text, .front = &all}, {.clock = &ink, .front = &all}});
    const GlassCoverage mask = group.clockGlassMask(renderer);
    TEST_CHECK(mask.x == 100 && mask.y == 50 && mask.width == 290 && mask.height == 200);
    TEST_CHECK(at(mask.alpha, mask, 140, 80) == 255 && at(mask.alpha, mask, 345, 225) == 255);
    TEST_CHECK(at(mask.alpha, mask, 240, 150) == 0);

    // Each keeps the outline that it has alone.
    const GlassShape whole = group.clockGlassShape(mask);
    const GlassShape alone = glassShape(text.clockGlassMask(renderer));
    TEST_CHECK(whole.pixels.size() == mask.alpha.size() && whole.spread == alone.spread);
    TEST_CHECK(whole.pixels[(225U - 50U) * 290U + (313U - 100U)] == alone.pixels[25U * 90U + 13U]);

    // What stands in front of one is not in front of the other.
    std::optional<std::vector<std::uint8_t>> front = group.front({}, mask);
    TEST_CHECK(front && at(*front, mask, 345, 225) == 255 && at(*front, mask, 140, 80) == 0);
    std::vector<std::uint8_t> moving(145U * 100U, 200);
    group.keepWhole(145, 100, moving);
    TEST_CHECK(moving[15U * 145U + 20U] == 0 && moving[87U * 145U + 122U] == 200);

    group.setClockGlassDrawn(true);
    TEST_CHECK(clock.glass && text.glass && !ink.glass);

    // With its depth off, a text is whole.
    group.set({.clock = &clock, .front = &none}, {{.clock = &text, .front = &all, .behind = false}});
    front = group.front({}, group.clockGlassMask(renderer));
    TEST_CHECK(front && front->empty());

    // One that only moved takes its outline along.
    text.move(320, 210);
    const GlassCoverage after = group.clockGlassMask(renderer);
    const GlassShape moved = group.clockGlassShape(after);
    TEST_CHECK(after.width == 310 && moved.pixels.size() == after.alpha.size());
    TEST_CHECK(moved.pixels[(235U - 50U) * 310U + (333U - 100U)] == alone.pixels[25U * 90U + 13U]);
  }

  void aNewShapeComesFromAWorker(Renderer& renderer) {
    const auto settle = [](const int& ready, int wanted) {
      return runDeferredUntil([&] { return ready >= wanted; }, std::chrono::seconds(20));
    };
    const GlassCoverage small = boxAt(100, 50, 80, 60);
    const GlassCoverage large = boxAt(100, 50, 160, 120);
    Clock clock(small);
    int ready = 0;
    ClockShaper shaper;
    shaper.setOnReady([&ready] { ++ready; });
    shaper.setClock(clock, true);

    // The first is there at once, and so is one that only moved.
    TEST_CHECK(shaper.clockGlassMask(renderer) == small);
    clock.move(130, 70);
    GlassCoverage shown = shaper.clockGlassMask(renderer);
    TEST_CHECK(shown == clock.clockGlassMask(renderer) && shaper.clockGlassShape(shown).x == 130);

    // Another look keeps the glass shown until its own is ready, and the newest wins.
    clock.set(boxAt(100, 50, 120, 90));
    TEST_CHECK(shaper.clockGlassMask(renderer) == shown);
    clock.set(large);
    TEST_CHECK(shaper.clockGlassMask(renderer) == shown);
    TEST_CHECK(settle(ready, 1));
    TEST_CHECK(shaper.clockGlassMask(renderer).width == 120);
    TEST_CHECK(settle(ready, 2));
    shown = shaper.clockGlassMask(renderer);
    TEST_CHECK(shown == large && shaper.clockGlassShape(shown).pixels == glassShape(large).pixels);

    // Gone at once, and a job from before does not replace what came back.
    clock.set(small);
    TEST_CHECK(shaper.clockGlassMask(renderer) == large);
    clock.set({});
    TEST_CHECK(shaper.clockGlassMask(renderer).alpha.empty());
    const GlassCoverage back = boxAt(100, 50, 100, 70);
    clock.set(back);
    TEST_CHECK(shaper.clockGlassMask(renderer) == back);
    TEST_CHECK(settle(ready, 3));
    TEST_CHECK(shaper.clockGlassMask(renderer) == back);

    // Large glass has fewer pixels while it keeps changing, in the same place, and all of them at rest.
    const GlassCoverage broad = boxAt(0, 0, 1800, 500);
    const GlassCoverage broader = boxAt(0, 0, 1820, 500);
    clock.set(broad);
    (void)shaper.clockGlassMask(renderer);
    TEST_CHECK(settle(ready, 4));
    (void)shaper.clockGlassMask(renderer);
    clock.set(broader);
    (void)shaper.clockGlassMask(renderer);
    TEST_CHECK(settle(ready, 5));
    shown = shaper.clockGlassMask(renderer);
    TEST_CHECK(shown.width == 1820 && shown.pixelWidth < 1820);
    TEST_CHECK(static_cast<int>(shown.alpha.size()) <= moving_glass::kMostPixels);
    TEST_CHECK(shaper.clockGlassShape(shown).pixels.size() == shown.alpha.size());
    TEST_CHECK(std::abs(shaper.clockGlassShape(shown).thickness - glassShape(broader).thickness) < 4.0F);
    TimerManager::instance().tickAt(std::chrono::steady_clock::now() + 2 * moving_glass::kRest);
    TEST_CHECK(ready >= 6);
    (void)shaper.clockGlassMask(renderer);
    TEST_CHECK(settle(ready, 7));
    TEST_CHECK(shaper.clockGlassMask(renderer) == broader);
  }

  void aCardHidesTheGlassUnderIt(StubRenderer& renderer) {
    Clock clock{boxAt(0, 0, 200, 100)};
    Clock text{boxAt(100, 0, 100, 100)};
    Front none{false};
    GlassGroup group;
    group.set({.clock = &clock, .front = &none}, {{.clock = &text, .front = &none}});
    const GlassCoverage mask = group.clockGlassMask(renderer);
    std::vector<std::uint8_t> out;
    TEST_CHECK(!group.cover(mask, mask.pixelWidth, mask.pixelHeight, {}, out));

    // Over the clock and under the text, whose letters stay.
    TEST_CHECK(group.setCards({{.box = {50.0F, 20.0F, 100.0F, 60.0F}, .radius = 12.0F, .parts = 1}}));
    TEST_CHECK(group.cover(mask, mask.pixelWidth, mask.pixelHeight, {}, out));
    TEST_CHECK(at(out, mask, 75, 50) == 255 && at(out, mask, 40, 50) == 0 && at(out, mask, 75, 10) == 0);
    TEST_CHECK(at(out, mask, 50, 20) == 0);
    TEST_CHECK(at(out, mask, 145, 50) == 0);

    // Over both.
    TEST_CHECK(group.setCards({{.box = {50.0F, 20.0F, 100.0F, 60.0F}, .radius = 12.0F, .parts = 2}}));
    TEST_CHECK(group.cover(mask, mask.pixelWidth, mask.pixelHeight, {}, out));
    TEST_CHECK(at(out, mask, 145, 50) == 255);

    // Beside the letters, where the group's rectangle is empty.
    Clock far{boxAt(300, 0, 100, 100)};
    GlassGroup wide;
    wide.set({.clock = &clock, .front = &none}, {{.clock = &far, .front = &none}});
    const GlassCoverage broad = wide.clockGlassMask(renderer);
    TEST_CHECK(wide.setCards({{.box = {220.0F, 20.0F, 60.0F, 60.0F}, .radius = 12.0F, .parts = 1}}));
    TEST_CHECK(wide.cover(broad, broad.pixelWidth, broad.pixelHeight, {}, out));
    TEST_CHECK(at(out, broad, 250, 50) == 255);

    // What stands in front of the glass already stays there.
    const std::vector<std::uint8_t> front(mask.alpha.size(), 90);
    TEST_CHECK(group.cover(mask, mask.pixelWidth, mask.pixelHeight, front, out));
    TEST_CHECK(at(out, mask, 75, 50) == 255 && at(out, mask, 40, 50) == 90);
  }

  void theHaloHasRoom() {
    const GlassCoverage letters = boxAt(10, 10, 60, 50);
    const GlassCoverage room = CutInk::padded(letters, 1.0F);
    TEST_CHECK(room.x < letters.x && room.width - letters.width == 2 * (letters.x - room.x));
    TEST_CHECK(at(room.alpha, room, 40, 35) == 255);
    const std::vector<std::uint8_t> halo = CutInk::haloOf(room, 1.0F);
    // Dark beside the letters, clear far from them.
    TEST_CHECK(at(halo, room, 20, 35) > 60 && at(halo, room, room.x, room.y) == 0);
  }

} // namespace

TEST_MAIN(glass_group) {
  StubRenderer renderer;
  aClockAloneIsItself(renderer);
  aTextJoinsTheClock(renderer);
  aNewShapeComesFromAWorker(renderer);
  aCardHidesTheGlassUnderIt(renderer);
  theHaloHasRoom();
  return 0;
}
