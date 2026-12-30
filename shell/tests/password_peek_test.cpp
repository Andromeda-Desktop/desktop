#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "render/scene/text_node.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/password_peek.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <string>
#include <string_view>

// Hold to show the password: when it shows, when it stops, and that the field keeps no letter of it.
namespace {

  constexpr std::string_view kSecret = "correct horse";

  // The text nodes that hold `text`, shown or not.
  int holding(const Node& node, std::string_view text) {
    int count = 0;
    if (const auto* one = dynamic_cast<const TextNode*>(&node); one != nullptr && one->text().contains(text)) {
      ++count;
    }
    for (const auto& child : node.children()) {
      count += holding(*child, text);
    }
    return count;
  }

  void checkPeek() {
    PasswordPeek peek;
    int changes = 0;
    peek.setOnChange([&] { ++changes; });
    // A mouse button or a finger: until it comes up.
    peek.hold(std::nullopt);
    TEST_CHECK(peek.shown() && changes == 1);
    peek.keyReleased(28);
    TEST_CHECK(peek.shown());
    peek.released();
    TEST_CHECK(!peek.shown() && changes == 2);
    // A key: until that key comes up, whatever the pointer or another key does.
    peek.hold(57);
    peek.released();
    peek.keyReleased(30);
    TEST_CHECK(peek.shown());
    peek.keyReleased(57);
    TEST_CHECK(!peek.shown() && changes == 4);
    // Assistive technology.
    peek.toggle();
    TEST_CHECK(peek.shown());
    peek.toggle();
    TEST_CHECK(!peek.shown() && changes == 6);
    // It ends by itself a few seconds after the last key, still held or not.
    peek.hold(57);
    const auto now = std::chrono::steady_clock::now();
    TimerManager::instance().tickAt(now + std::chrono::seconds(7));
    TEST_CHECK(peek.shown());
    TimerManager::instance().tickAt(now + std::chrono::seconds(9));
    TEST_CHECK(!peek.shown() && changes == 8);
    peek.end();
    peek.typed();
    TEST_CHECK(!peek.shown() && changes == 8);
  }

} // namespace

TEST_MAIN(password_peek) {
  checkPeek();

  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  RenderTarget target;
  target.createOffscreen(context);
  target.setContentScale(1.0F);
  target.setLogicalSize(1920, 1080);
  target.resize(1920, 1080);
  Renderer& renderer = target.renderer();
  for (const AuthLayout layout : {AuthLayout::Picture, AuthLayout::Centered}) {
    Node root;
    root.setSize(1920.0F, 1080.0F);
    AnimationManager animations;
    AuthColumn column;
    column.build(root, animations);
    AuthColumn::State state;
    state.clockLines = {"10:09"};
    state.user = "Asha";
    state.placeholder = "Password";
    state.peek = true;
    const AuthPlacement place = placeAuth({.layout = layout, .sw = 1920, .sh = 1080, .scale = 1});
    const auto draw = [&](std::string_view shown) {
      column.setState(state);
      column.setUnlocking(true, true);
      column.layout(renderer, place, 1920, 1.0F, shown);
      (void)context.renderScene(target, &root);
    };
    // Nothing typed: no button.
    draw({});
    TEST_CHECK(column.peekRect().empty());
    state.passwordLength = kSecret.size();
    state.trailing = AuthColumn::Trailing::Go;
    draw({});
    const AuthRect button = column.peekRect();
    TEST_CHECK(!button.empty() && column.capsule().contains(button.x, button.y));
    TEST_CHECK(column.capsule().contains(button.x + button.w, button.y + button.h));
    TEST_CHECK(holding(root, kSecret) == 0);
    draw(kSecret);
    TEST_CHECK(holding(root, kSecret) == 1 && column.peekRect() == button);
    draw({});
    TEST_CHECK(holding(root, kSecret) == 0);
    // Being checked: no button.
    state.trailing = AuthColumn::Trailing::Checking;
    draw({});
    TEST_CHECK(column.peekRect().empty());
  }
  target.destroy();
  return 0;
}
