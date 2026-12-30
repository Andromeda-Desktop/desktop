#include "render/animation/animation_manager.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/greeting_line.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace {

  constexpr std::uint32_t kW = 720;
  constexpr std::uint32_t kH = 200;
  // The greeting box of auth_layout.cpp (600 x 96), with the 24 px gap and more around it.
  constexpr AuthRect kBox{.x = 60.0F, .y = 52.0F, .w = 600.0F, .h = 96.0F};

  // The drawn pixels' box and total ink.
  struct Ink {
    int left = static_cast<int>(kW);
    int top = static_cast<int>(kH);
    int right = 0;
    int bottom = 0;
    double sum = 0.0;
  };

  class Stage {
  public:
    explicit Stage(RenderContext& context) : m_context(context) {
      m_target.createOffscreen(context);
      m_target.setContentScale(1.0F);
      m_target.setLogicalSize(kW, kH);
      m_target.resize(kW, kH);
      m_root.setSize(kW, kH);
      m_root.setAnimationManager(&m_animations);
      m_line.build(m_root, m_animations);
    }
    ~Stage() { m_target.destroy(); }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    void show(std::string_view font, std::string_view text, std::string_view animation) {
      AuthColumn::State state;
      fillAuthGreeting(state, {.enabled = true, .text = text, .font = font, .animation = animation, .after = "stay"});
      m_line.layout(
          m_target.renderer(), kBox,
          {.text = state.greetingText,
           .family = state.greetingFamily,
           .weight = state.greetingWeight,
           .size = state.greetingSize,
           .devanagari = state.greetingDevanagari,
           .animation = state.greetingAnimation,
           .ink = rgba(1.0F, 1.0F, 1.0F),
           .accent = rgba(0.5F, 0.5F, 1.0F)}
      );
    }
    void play() { m_line.play(true); }
    // Runs the animations for `ms` in small frames: one long frame counts as a stall and is cut short.
    void run(int ms) {
      for (int t = 0; t < ms; t += kFrameMs) {
        m_now += std::chrono::milliseconds(kFrameMs);
        m_animations.tickAt(m_now);
      }
    }

    std::vector<std::uint8_t> pixels() {
      std::vector<std::uint8_t> out(static_cast<std::size_t>(kW) * kH * 4);
      TEST_CHECK(m_context.renderScene(m_target, &m_root));
      TEST_CHECK(m_context.readPixels(m_target, out));
      return out;
    }

  private:
    static constexpr int kFrameMs = 10;
    RenderContext& m_context;
    RenderTarget m_target;
    AnimationManager m_animations;
    std::chrono::steady_clock::time_point m_now = std::chrono::steady_clock::now();
    Node m_root;
    GreetingLine m_line;
  };

  // The white ink; the shadow under it is black.
  Ink inkOf(const std::vector<std::uint8_t>& pixels) {
    Ink ink;
    for (int y = 0; y < static_cast<int>(kH); ++y) {
      for (int x = 0; x < static_cast<int>(kW); ++x) {
        const int v = pixels[(static_cast<std::size_t>(y) * kW + static_cast<std::size_t>(x)) * 4];
        ink.sum += v;
        if (v > 40) {
          ink.left = std::min(ink.left, x);
          ink.right = std::max(ink.right, x + 1);
          ink.top = std::min(ink.top, y);
          ink.bottom = std::max(ink.bottom, y + 1);
        }
      }
    }
    return ink;
  }

  int largestDifference(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
    int most = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
      most = std::max(most, std::abs(int{a[i]} - int{b[i]}));
    }
    return most;
  }

} // namespace

TEST_MAIN(greeting_line) {
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  {
    // Tall signs above, deep ones below, conjuncts, and both scripts on one line.
    constexpr std::string_view kTexts[] = {
        "शुभ प्रभात", "हाँसौँ, दुर्गा कृष्ण", "नमस्ते Amay", "Hello, ज्ञानेन्द्र!", "नयाँ वर्षको हार्दिक शुभकामना",
    };
    for (const GreetingFont& font : greetingFonts()) {
      // The bundled face is there under the name the table gives it, so the text never falls to a system font.
      TEST_CHECK(lockFontFamily(font.devanagari.file, font.devanagari.family) == font.devanagari.family);
      for (const std::string_view text : kTexts) {
        Stage stage(context);
        stage.show(font.id, text, "rise");
        const std::vector<std::uint8_t> rest = stage.pixels();
        const Ink ink = inkOf(rest);
        // Clear of the clock above and the avatar below (24 away each), and in the middle of the box.
        TEST_CHECK(ink.sum > 0.0 && ink.top >= static_cast<int>(kBox.y) - 16);
        TEST_CHECK(ink.bottom <= static_cast<int>(kBox.bottom()) + 16);
        TEST_CHECK(std::abs((ink.top + ink.bottom) / 2 - static_cast<int>(kBox.y + kBox.h * 0.5F)) <= 2);
        TEST_CHECK(ink.left >= static_cast<int>(kBox.x) - 24 && ink.right <= static_cast<int>(kBox.right()) + 24);
        // Rise draws each cluster by itself: once they have landed they make the same line as the whole text.
        stage.play();
        const int clusters = static_cast<int>(greetingClusters(text).size());
        const float landed = greetingDurationMs(GreetingAnimation::Rise, clusters) - 252.0F;
        stage.run(static_cast<int>(landed));
        const Ink risen = inkOf(stage.pixels());
        // Kerning between two clusters is not in their own labels: a few px at the end of the line.
        TEST_CHECK(std::abs(risen.left - ink.left) <= 2 && std::abs(risen.right - ink.right) <= 4);
        TEST_CHECK(std::abs(risen.top - ink.top) <= 1 && std::abs(risen.bottom - ink.bottom) <= 1);
        TEST_CHECK(std::abs(risen.sum - ink.sum) <= ink.sum * 0.08);
      }
    }
  }
  // Every animation ends in the still line.
  for (const std::string_view animation : greetingAnimationNames()) {
    Stage stage(context);
    stage.show("flowing", "नमस्ते Amay", animation);
    const std::vector<std::uint8_t> rest = stage.pixels();
    stage.play();
    TEST_CHECK(largestDifference(stage.pixels(), rest) > 100);
    stage.run(5000);
    TEST_CHECK(largestDifference(stage.pixels(), rest) == 0);
  }
  // Write reveals from the left: halfway there is ink on the left only.
  {
    Stage stage(context);
    stage.show("flowing", "शुभ प्रभात", "write");
    const Ink whole = inkOf(stage.pixels());
    stage.play();
    stage.run(1400);
    const Ink half = inkOf(stage.pixels());
    TEST_CHECK(half.sum > 0.0 && std::abs(half.left - whole.left) <= 2);
    TEST_CHECK(half.right < whole.left + (whole.right - whole.left) * 2 / 3);
  }
  context.cleanup();
  shared.cleanup();
  return 0;
}
