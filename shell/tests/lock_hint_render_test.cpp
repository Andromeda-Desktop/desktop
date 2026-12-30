#include "render/animation/animation_manager.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/auth_layout.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/style.h"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

// What the lock screen draws under the password field when fingerprint is off for the lock, with and without the
// user's own lock screen text (lockscreen.owner_message, "Let's Continue" on the laptop that showed the bug): the red
// line sits right under the field and the user's text below it, both on screen and apart.
namespace {

  constexpr std::uint32_t kW = 1280;
  constexpr std::uint32_t kH = 800;
  constexpr auto kLockout = "Too many fingerprint attempts. Enter your password to unlock.";

  struct Frame {
    std::vector<std::uint8_t> pixels = std::vector<std::uint8_t>(std::size_t{kW} * kH * 4);
    [[nodiscard]] const std::uint8_t* at(std::uint32_t x, std::uint32_t y) const {
      return &pixels[(std::size_t{y} * kW + x) * 4];
    }
    // Rows [y0, y1) holding drawn text in the danger colour (red well above green) or in a neutral ink.
    [[nodiscard]] int count(std::uint32_t y0, std::uint32_t y1, bool red) const {
      int n = 0;
      for (std::uint32_t y = y0; y < y1 && y < kH; ++y) {
        for (std::uint32_t x = 0; x < kW; ++x) {
          const std::uint8_t* p = at(x, y);
          if (p[3] < 160) {
            continue;
          }
          const bool isRed = p[0] > p[1] + 60 && p[0] > p[2] + 40;
          const bool isNeutral = !isRed && p[0] > 150 && p[1] > 150 && p[2] > 150;
          n += (red ? isRed : isNeutral) ? 1 : 0;
        }
      }
      return n;
    }
  };

  Frame draw(RenderContext& context, const std::string& owner, const std::string& name) {
    RenderTarget target;
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    target.setLogicalSize(kW, kH);
    target.resize(kW, kH);
    Node root;
    root.setSize(kW, kH);
    AnimationManager animations;
    AuthColumn column;
    column.build(root, animations);
    const AuthPlacement place = placeAuth({.sw = kW, .sh = kH, .scale = 1});
    AuthColumn::State state;
    state.user = "amay-jha";
    state.placeholder = "Password";
    state.time = "8:37";
    state.date = "Wednesday, 23 December";
    state.hint = kLockout;
    state.hintError = true;
    state.ownerMessage = owner;
    column.setState(std::move(state));
    column.layout(target.renderer(), place, kW, 1.0F);
    Frame frame;
    (void)context.renderScene(target, &root);
    TEST_CHECK(context.readPixels(target, frame.pixels));
    if (const char* dir = std::getenv("LOCK_HINT_SHOTS"); dir != nullptr) {
      std::ofstream(std::string(dir) + "/" + name + ".rgba", std::ios::binary)
          .write(reinterpret_cast<const char*>(frame.pixels.data()), static_cast<std::streamsize>(frame.pixels.size()));
    }
    target.destroy();
    return frame;
  }

} // namespace

TEST_MAIN(lock_hint_render) {
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);

  const AuthPlacement place = placeAuth({.sw = kW, .sh = kH, .scale = 1});
  const auto hintTop = static_cast<std::uint32_t>(place.capsule.y + place.capsule.h + 12.0F);
  const auto line = static_cast<std::uint32_t>(Tokens::typeFootnote.line);
  // The hint takes at most two lines; the owner text starts 24 below it.
  const std::uint32_t hintBottom = hintTop + 2 * line;
  const std::uint32_t ownerTop = hintTop + line + 24;

  const Frame plain = draw(context, {}, "lockout");
  const Frame custom = draw(context, "Let's Continue", "lockout-custom-text");

  // The red line is drawn right under the field, with or without the custom text, and in the same place.
  TEST_CHECK(plain.count(hintTop, hintBottom, true) > 200);
  TEST_CHECK(custom.count(hintTop, hintBottom, true) == plain.count(hintTop, hintBottom, true));
  // Nothing red below the line in either frame: the custom text is not the error colour and does not cover it.
  TEST_CHECK(plain.count(hintBottom + 2, kH, true) == 0);
  TEST_CHECK(custom.count(hintBottom + 2, kH, true) == 0);
  // The custom text is drawn under the line, apart from it.
  TEST_CHECK(plain.count(ownerTop, ownerTop + 3 * line, false) == 0);
  TEST_CHECK(custom.count(ownerTop, ownerTop + 3 * line, false) > 50);
  return 0;
}
