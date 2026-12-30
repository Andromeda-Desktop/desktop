#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/lock_eye.h"
#include "shell/auth/lock_eye_mind.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

  constexpr std::uint32_t kW = 1280;
  constexpr std::uint32_t kH = 800;

  // The lock screen's column at 1280 x 800, on a clock of the test's own.
  struct Scene {
    RenderContext& context;
    RenderTarget target;
    Node root;
    AnimationManager animations;
    AuthColumn column;
    RectNode* pointer = nullptr;
    AuthPlacement place = placeAuth({.sw = kW, .sh = kH, .scale = 1});
    std::vector<std::uint8_t> pixels = std::vector<std::uint8_t>(std::size_t{kW} * kH * 4);
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    double ms = 0;
    std::size_t typed = 0;
    std::uint32_t arrivals = 0;
    bool logo = false;
    bool eyeOn = true;
    // LOCK_EYE_FILM=<dir>: the frames of the scenes that run with a name, as raw RGBA at 30 a second.
    std::string film;
    int frame = 0;

    explicit Scene(RenderContext& c) : context(c) {
      target.createOffscreen(context);
      target.setContentScale(1.0F);
      target.setLogicalSize(kW, kH);
      target.resize(kW, kH);
      root.setSize(kW, kH);
      column.build(root, animations);
      column.eye().setClock([this] { return ms; });
      auto dot = std::make_unique<RectNode>();
      dot->setStyle(RoundedRectStyle{.fill = rgba(1.0F, 1.0F, 1.0F, 1.0F), .radius = Radii(7.0F)});
      dot->setSize(14.0F, 14.0F);
      dot->setZIndex(20);
      dot->setVisible(false);
      pointer = static_cast<RectNode*>(root.addChild(std::move(dot)));
    }
    ~Scene() { target.destroy(); }

    void layout() {
      AuthColumn::State state;
      state.user = "amay";
      state.placeholder = "Password";
      state.time = "11:45";
      state.clockLines = {"11:45"};
      state.date = "Monday, 28 December";
      state.passwordLength = typed;
      state.trailing = typed > 0 ? AuthColumn::Trailing::Go : AuthColumn::Trailing::None;
      state.logo = logo;
      state.eye = eyeOn;
      state.eyeArrivals = arrivals;
      column.setState(std::move(state));
      column.layout(target.renderer(), place, kW, 1.0F);
    }
    void run(int length) {
      for (int t = 0; t < length; t += 10) {
        now += std::chrono::milliseconds(10);
        ms += 10;
        column.eye().wake();
        animations.tickAt(now);
        if (!film.empty() && static_cast<int>(ms / 10) * 3 / 10 != static_cast<int>(ms / 10 - 1) * 3 / 10) {
          const char* dir = std::getenv("LOCK_EYE_FILM");
          if (dir != nullptr) {
            draw();
            write(std::format("{}/{}-{:04}.rgba", dir, film, frame++));
          }
        }
      }
    }
    void write(const std::string& path) {
      std::ofstream(path, std::ios::binary)
          .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    }
    void draw() {
      (void)context.renderScene(target, &root);
      TEST_CHECK(context.readPixels(target, pixels));
    }
    void movePointer(float x, float y) {
      pointer->setVisible(true);
      pointer->setPosition(x - 7.0F, y - 7.0F);
      column.eye().lookAt(x, y);
    }
    // How many pixels are the pupils' colour, and where their middle is.
    struct Pupils {
      int count = 0;
      float x = 0;
      float y = 0;
      // The tallest run of them in one column of pixels: the opening of the eye.
      int tall = 0;
    };
    Pupils pupils() {
      draw();
      Pupils p;
      for (std::uint32_t x = 0; x < kW; ++x) {
        int run = 0;
        for (std::uint32_t y = 0; y < kH; ++y) {
          const std::uint8_t* at = &pixels[(std::size_t{y} * kW + x) * 4];
          if (at[0] > 100 && at[0] < 150 && at[1] > 225 && at[2] > 210 && at[2] < 245) {
            ++p.count;
            p.x += static_cast<float>(x);
            p.y += static_cast<float>(y);
            p.tall = std::max(p.tall, ++run);
          } else {
            run = 0;
          }
        }
      }
      if (p.count > 0) {
        p.x /= static_cast<float>(p.count);
        p.y /= static_cast<float>(p.count);
      }
      return p;
    }
  };

  void checkPeeks(RenderContext& context) {
    Scene scene(context);
    scene.film = "waiting";
    scene.arrivals = 1;
    scene.layout();
    TEST_CHECK(scene.pupils().count == 0);
    scene.run(2000);
    const auto ahead = scene.pupils();
    const EyeSpot spot = lockEyeSpot(EyePlace::BottomLeft, scene.place, kW, 1.0F, false);
    TEST_CHECK(ahead.count > 40 && std::abs(ahead.x - spot.x) < 6 && ahead.y > kH - 40);
    scene.run(500);
    TEST_CHECK(scene.pupils().x > ahead.x + 2);
    scene.run(600);
    TEST_CHECK(scene.pupils().x < ahead.x - 2);
    scene.run(1300);
    TEST_CHECK(scene.pupils().count == 0);
    // Away, it costs no frame: nothing moves any more.
    TEST_CHECK(!scene.animations.hasActive());
  }

  void checkPointer(RenderContext& context) {
    Scene scene(context);
    scene.film = "pointer";
    scene.layout();
    const EyeSpot spot = lockEyeSpot(EyePlace::BottomLeft, scene.place, kW, 1.0F, false);
    for (int i = 0; i <= 60; ++i) {
      scene.movePointer(900.0F - static_cast<float>(i) * 12.0F, 250.0F + static_cast<float>(i) * 6.0F);
      scene.run(30);
    }
    scene.run(200);
    const auto left = scene.pupils();
    TEST_CHECK(left.count > 40 && left.x < spot.x);
    for (int i = 0; i <= 60; ++i) {
      scene.movePointer(180.0F + static_cast<float>(i) * 14.0F, 610.0F - static_cast<float>(i) * 2.0F);
      scene.run(30);
    }
    scene.run(200);
    TEST_CHECK(scene.pupils().x > left.x + 4);
    scene.run(3000);
    TEST_CHECK(scene.pupils().count == 0 && !scene.animations.hasActive());
  }

  void checkPassword(RenderContext& context) {
    Scene scene(context);
    scene.film = "password";
    scene.layout();
    scene.run(300);
    scene.typed = 1;
    scene.layout();
    scene.run(200);
    const auto open = scene.pupils();
    scene.run(700);
    const auto shut = scene.pupils();
    TEST_CHECK(open.tall > shut.tall + 2 && shut.tall <= 4 && shut.count > 20);
    TEST_CHECK(std::abs(shut.x - scene.place.columnCx) < 3);
    TEST_CHECK(!scene.animations.hasActive());
    // It looks the same after one letter and after nine, and does not move for a key.
    const std::vector<std::uint8_t> before = scene.pixels;
    const auto bottom = static_cast<std::ptrdiff_t>(std::size_t{kW} * (kH - 60) * 4);
    while (scene.typed < 9) {
      ++scene.typed;
      scene.layout();
      TEST_CHECK(!scene.animations.hasActive());
      scene.run(140);
      scene.draw();
      TEST_CHECK(std::equal(scene.pixels.begin() + bottom, scene.pixels.end(), before.begin() + bottom));
    }
    // Wrong: open eyes, and a shake that ends where it began.
    scene.typed = 0;
    scene.layout();
    scene.column.playRejected();
    float least = 1e6F;
    float most = 0;
    for (int i = 0; i < 30; ++i) {
      scene.run(20);
      const auto p = scene.pupils();
      least = std::min(least, p.x);
      most = std::max(most, p.x);
    }
    TEST_CHECK(most - least > 3);
    scene.run(400);
    const auto after = scene.pupils();
    TEST_CHECK(after.tall > shut.tall + 2 && std::abs(after.x - scene.place.columnCx) < 3);
    // Right: it smiles as it goes, and is gone well before a second is over.
    scene.typed = 4;
    scene.layout();
    scene.run(900);
    scene.column.eye().playAccepted();
    scene.run(70);
    TEST_CHECK(scene.pupils().count > 20);
    scene.run(600);
    TEST_CHECK(scene.pupils().count == 0 && !scene.animations.hasActive());
    scene.film.clear();
  }

  void checkOff(RenderContext& context) {
    // Beside the whole logo, or switched off: no eye of its own, whatever happens.
    for (const bool logo : {true, false}) {
      Scene scene(context);
      scene.logo = logo;
      scene.eyeOn = logo;
      scene.arrivals = 1;
      scene.typed = 3;
      scene.layout();
      scene.column.eye().lookAt(300, 300);
      scene.column.playRejected();
      scene.run(2000);
      scene.column.eye().playAccepted();
      TEST_CHECK(scene.pupils().count == 0);
    }
  }

  void checkReduced(RenderContext& context) {
    MotionService::instance().setReduced(true);
    Scene scene(context);
    scene.film = "reduced";
    scene.arrivals = 1;
    scene.layout();
    scene.column.eye().lookAt(300, 300);
    scene.run(1500);
    TEST_CHECK(scene.pupils().count == 0 && !scene.animations.hasActive());
    scene.typed = 1;
    scene.layout();
    scene.run(400);
    const auto shut = scene.pupils();
    TEST_CHECK(shut.count > 20 && shut.tall <= 4 && !scene.animations.hasActive());
    scene.typed = 0;
    scene.layout();
    scene.column.eye().playRejected();
    for (int i = 0; i < 10; ++i) {
      scene.run(20);
      TEST_CHECK(std::abs(scene.pupils().x - scene.place.columnCx) < 3);
    }
    scene.run(3000);
    TEST_CHECK(scene.pupils().count == 0);
    MotionService::instance().setReduced(false);
  }

} // namespace

TEST_MAIN(lock_eye) {
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  checkPeeks(context);
  checkPointer(context);
  checkPassword(context);
  checkOff(context);
  checkReduced(context);
  context.cleanup();
  shared.cleanup();
  return 0;
}
