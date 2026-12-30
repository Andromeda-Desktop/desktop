#include "render/animation/animation_manager.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/logo_mark.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace {

  constexpr std::uint32_t kW = 480;
  constexpr std::uint32_t kH = 360;
  // The logo's box: the A.
  constexpr AuthRect kBox{.x = 200, .y = 100, .w = 160, .h = 160};

  struct Scene {
    RenderContext& context;
    RenderTarget target;
    Node root;
    AnimationManager animations;
    LogoMark logo;
    std::vector<std::uint8_t> pixels = std::vector<std::uint8_t>(std::size_t{kW} * kH * 4);
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    int greeted = 0;

    explicit Scene(RenderContext& c) : context(c) {
      target.createOffscreen(context);
      target.setContentScale(1.0F);
      target.setLogicalSize(kW, kH);
      target.resize(kW, kH);
      root.setSize(kW, kH);
      logo.build(root, animations);
    }
    ~Scene() { target.destroy(); }
    void play(bool peeks, bool motion) {
      logo.layout(target.renderer(), kBox, kH);
      logo.play(peeks, motion, [this] { ++greeted; });
    }
    void run(int ms) {
      for (; ms > 0; ms -= 10) {
        now += std::chrono::milliseconds(10);
        animations.tickAt(now);
      }
    }
    // Draws, and with LOGO_MARK_SHOTS=<dir> set keeps the frame as a raw RGBA file for a look.
    void draw(const std::string& name) {
      (void)context.renderScene(target, &root); // false when nothing changed since the last frame
      TEST_CHECK(context.readPixels(target, pixels));
      if (const char* dir = std::getenv("LOGO_MARK_SHOTS"); dir != nullptr) {
        std::ofstream(std::string(dir) + "/" + name + ".rgba", std::ios::binary)
            .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      }
    }
    const std::uint8_t* at(std::uint32_t x, std::uint32_t y) { return &pixels[(std::size_t{y} * kW + x) * 4]; }
    int alphaIn(std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1) {
      int most = 0;
      for (std::uint32_t y = y0; y < y1; ++y) {
        for (std::uint32_t x = x0; x < x1; ++x) {
          most = std::max(most, int{at(x, y)[3]});
        }
      }
      return most;
    }
    // The finished logo: a white A top, a dark visor on it, nothing beside or below.
    void checkRest() {
      TEST_CHECK(at(280, 118)[0] > 230 && at(280, 118)[3] > 230);
      TEST_CHECK(at(280, 208)[3] > 230 && at(280, 208)[0] < 60);
      TEST_CHECK(alphaIn(0, 0, 150, kH) == 0 && alphaIn(0, 290, kW, kH) == 0);
    }
  };

  // The whole login screen: clock, logo and greeting play together.
  void checkColumn(RenderContext& context) {
    constexpr std::uint32_t kColumnW = 1280;
    constexpr std::uint32_t kColumnH = 800;
    RenderTarget target;
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    target.setLogicalSize(kColumnW, kColumnH);
    target.resize(kColumnW, kColumnH);
    Node root;
    root.setSize(kColumnW, kColumnH);
    AnimationManager animations;
    AuthColumn column;
    column.build(root, animations);
    std::vector<std::uint8_t> pixels(std::size_t{kColumnW} * kColumnH * 4);
    auto now = std::chrono::steady_clock::now();

    const AuthPlacement place = placeAuth({.sw = kColumnW, .sh = kColumnH, .scale = 1, .greeting = true, .logo = true});
    TEST_CHECK(!place.logo.empty() && !place.greeting.empty());
    const auto layout = [&](std::uint32_t play) {
      AuthColumn::State state;
      state.user = "amay";
      state.placeholder = "Password";
      state.time = "11:45";
      state.date = "Wednesday, 23 December";
      fillAuthGreeting(
          state,
          {.enabled = true,
           .text = "Welcome, pal",
           .font = "flowing",
           .animation = "write",
           .after = "stay",
           .play = play}
      );
      fillAuthLogo(state, {.enabled = true, .peeks = true, .play = play});
      column.setState(std::move(state));
      column.layout(target.renderer(), place, kColumnW, 1.0F);
    };
    const auto run = [&](int ms) {
      for (; ms > 0; ms -= 10) {
        now += std::chrono::milliseconds(10);
        animations.tickAt(now);
      }
    };
    const auto shown = [&](const AuthRect& box, const std::string& name) {
      (void)context.renderScene(target, &root);
      TEST_CHECK(context.readPixels(target, pixels));
      if (const char* dir = std::getenv("LOGO_MARK_SHOTS"); dir != nullptr) {
        std::ofstream(std::string(dir) + "/" + name + ".rgba", std::ios::binary)
            .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      }
      int count = 0;
      for (auto y = static_cast<std::uint32_t>(box.y); y < static_cast<std::uint32_t>(box.bottom()); ++y) {
        for (auto x = static_cast<std::uint32_t>(box.x); x < static_cast<std::uint32_t>(box.right()); ++x) {
          count += pixels[(std::size_t{y} * kColumnW + x) * 4 + 3] > 128 ? 1 : 0;
        }
      }
      return count;
    };

    layout(1);
    run(1500);
    TEST_CHECK(shown(place.greeting, "column-peek") == 0);
    // A tick of the clock lays out again and restarts nothing.
    layout(1);
    run(2900);
    TEST_CHECK(shown(place.greeting, "column-before") == 0);
    run(1200);
    layout(1);
    const int part = shown(place.greeting, "column-together");
    TEST_CHECK(part > 0 && shown(place.logo, "column-together") > 0);
    run(5000);
    const int whole = shown(place.greeting, "column-end");
    TEST_CHECK(whole > part);

    // Played again, and cut short by a key while the eye still peeks: both are there at once.
    layout(2);
    run(1500);
    TEST_CHECK(shown(place.greeting, "column-again") == 0);
    column.finishIntro();
    run(260);
    TEST_CHECK(shown(place.greeting, "column-key") == whole);
    target.destroy();
  }

} // namespace

TEST_MAIN(logo_mark) {
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);

  {
    // Never asked to play: still.
    Scene scene(context);
    scene.logo.layout(scene.target.renderer(), kBox, kH);
    scene.draw("rest");
    scene.checkRest();
    // Waiting for its play: hidden. No room: hidden.
    scene.logo.setWaiting(true);
    scene.logo.layout(scene.target.renderer(), kBox, kH);
    scene.draw("waiting");
    TEST_CHECK(scene.alphaIn(0, 0, kW, kH) == 0);
    scene.logo.setWaiting(false);
    scene.logo.layout(scene.target.renderer(), {}, kH);
    scene.draw("no-room");
    TEST_CHECK(scene.alphaIn(0, 0, kW, kH) == 0);
  }
  {
    // The hop: the greeting's turn comes once, before the eye lands; the play ends as the finished logo.
    Scene scene(context);
    scene.play(false, true);
    scene.run(400);
    TEST_CHECK(scene.greeted == 0);
    scene.run(200);
    TEST_CHECK(scene.greeted == 1);
    scene.run(700);
    scene.draw("hop-1300");
    TEST_CHECK(scene.alphaIn(60, 150, 170, 280) > 200); // the eye, left of the A
    scene.run(1550);
    scene.draw("hop-2850");
    scene.run(500);
    scene.draw("hop-3350");
    scene.run(1500);
    scene.draw("hop-end");
    scene.checkRest();
    TEST_CHECK(scene.greeted == 1);
  }
  {
    // The login screen: a look over the bottom left, then the top left, with no A yet.
    Scene scene(context);
    scene.play(true, true);
    scene.run(1500);
    scene.draw("peek-bottom");
    TEST_CHECK(scene.alphaIn(20, 320, 130, kH) > 230 && scene.alphaIn(0, 0, kW, 250) == 0);
    scene.run(2500);
    scene.draw("peek-top");
    TEST_CHECK(scene.alphaIn(20, 0, 130, 40) > 230 && scene.alphaIn(0, 100, kW, kH) == 0);
    TEST_CHECK(scene.greeted == 0);
    // A key: the finished logo in a moment, and the greeting's turn at once.
    scene.logo.finish();
    TEST_CHECK(scene.greeted == 1);
    scene.run(260);
    scene.draw("key");
    scene.checkRest();
    TEST_CHECK(scene.greeted == 1);
  }
  {
    // Reduce Motion: it only fades in, and the greeting does not wait.
    Scene scene(context);
    scene.play(true, false);
    TEST_CHECK(scene.greeted == 1);
    scene.run(150);
    scene.draw("fade");
    TEST_CHECK(scene.at(280, 118)[3] > 60 && scene.at(280, 118)[3] < 200);
    scene.run(200);
    scene.draw("fade-end");
    scene.checkRest();
  }
  checkColumn(context);
  context.cleanup();
  shared.cleanup();
  return 0;
}
