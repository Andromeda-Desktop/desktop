#include "core/input/key_modifiers.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "shell/auth/auth_chrome.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

// The Picture layout's row: what stands in it, that nothing overlaps on any screen, and every key it takes.
namespace {

  using Hit = AuthChrome::Hit;
  using Menu = AuthChrome::Menu;
  using Result = AuthChrome::KeyResult;
  using Target = AuthChrome::Target;

  AuthChrome::State full() {
    AuthChrome::State state;
    state.row = true;
    state.people = {{"asha", "Asha", "", true}, {"bibek", "Bibek", "", false}, {"maya", "Maya", "", false},
                    {"ram", "Ram", "", false}};
    state.loggedIn = "Logged in";
    state.more = "3 more";
    state.otherPeople = "Other people";
    state.sessionLabel = "Andromeda";
    state.sessionName = "Session";
    state.layoutLabel = "English (US)";
    state.layoutName = "Keyboard layout";
    state.keyboard = true;
    state.keyboardName = "On-screen keyboard";
    state.powerName = "Power";
    state.networkGlyph = "wifi";
    state.batteryGlyph = "battery-3";
    state.batteryText = "82 %";
    return state;
  }

  // What stands across the middle of the row, from its start to its end, without the repeats.
  std::vector<Hit> across(const AuthChrome& chrome, float sw, float y) {
    std::vector<Hit> out;
    for (float x = 1.0F; x < sw; x += 1.0F) {
      if (const Hit hit = chrome.hitTest(x, y); hit.target != Target::None && (out.empty() || !(out.back() == hit))) {
        out.push_back(hit);
      }
    }
    return out;
  }

} // namespace

TEST_MAIN(lock_row_render) {
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);

  struct Screen {
    const char* name;
    std::uint32_t w;
    std::uint32_t h;
  };
  for (const Screen& screen : {Screen{"laptop", 1280, 720}, Screen{"portrait", 720, 1280}, Screen{"small", 1024, 600}}) {
    RenderTarget target;
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    target.setLogicalSize(screen.w, screen.h);
    target.resize(screen.w, screen.h);
    Renderer& renderer = target.renderer();
    const auto sw = static_cast<float>(screen.w);
    const auto sh = static_cast<float>(screen.h);
    Node root;
    root.setSize(sw, sh);
    auto back = std::make_unique<RectNode>();
    back->setSize(sw, sh);
    back->setStyle(RoundedRectStyle{.fill = Color{.r = 0.16F, .g = 0.2F, .b = 0.26F, .a = 1.0F}});
    root.addChild(std::move(back));
    AuthChrome chrome;
    chrome.build(root);
    const auto lay = [&](const AuthChrome::State& state) {
      chrome.setState(state);
      chrome.layout(renderer, sw, sh, 1.0F);
    };
    const auto press = [&](std::uint32_t sym, std::uint32_t modifiers = 0) { return chrome.key(sym, modifiers); };
    const auto shot = [&](const std::string& name) {
      const char* dir = std::getenv("LOCK_ROW_SHOTS");
      if (dir == nullptr) {
        return;
      }
      std::vector<std::uint8_t> pixels(std::size_t{screen.w} * screen.h * 4);
      (void)context.renderScene(target, &root);
      TEST_CHECK(context.readPixels(target, pixels));
      std::ofstream(std::string(dir) + "/" + screen.name + "-" + name + ".rgba", std::ios::binary)
          .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    };

    // Everything there is, in order, and nothing over anything.
    AuthChrome::State state = full();
    lay(state);
    const float y = sh - 38.0F;
    const std::vector<Hit> all{{Target::People, -1}, {Target::Session, -1}, {Target::Layout, -1},
                               {Target::Keyboard, -1}, {Target::Power, -1}};
    TEST_CHECK(across(chrome, sw, y) == all);
    TEST_CHECK(accessibleGaps(root).empty());
    shot("full");

    // Hidden at rest: nothing can be pressed until it is mostly there.
    chrome.setShown(0.2F);
    TEST_CHECK(across(chrome, sw, y).empty());
    chrome.setShown(1.0F);

    // No key is the row's until Tab; Tab walks it and ends at the password, both ways.
    TEST_CHECK(press(XKB_KEY_Return).result == Result::Ignored);
    TEST_CHECK(press(XKB_KEY_a).result == Result::Ignored);
    TEST_CHECK(chrome.focusedArea() == nullptr);
    for (const Hit& control : all) {
      TEST_CHECK(press(XKB_KEY_Tab).result == Result::Used);
      TEST_CHECK(chrome.focusedArea() != nullptr);
      const AuthChrome::KeyAnswer answer = press(XKB_KEY_Return);
      TEST_CHECK(answer.result == Result::Press && answer.hit == control);
    }
    lay(state);
    shot("focus");
    TEST_CHECK(press(XKB_KEY_Tab).result == Result::Used);
    TEST_CHECK(chrome.focusedArea() == nullptr);
    TEST_CHECK(press(XKB_KEY_ISO_Left_Tab, KeyMod::Shift).result == Result::Used);
    TEST_CHECK(press(XKB_KEY_space).hit.target == Target::Power);
    TEST_CHECK(press(XKB_KEY_Left).result == Result::Used);
    TEST_CHECK(press(XKB_KEY_space).hit.target == Target::Keyboard);
    TEST_CHECK(press(XKB_KEY_Escape).result == Result::Used);
    TEST_CHECK(chrome.focusedArea() == nullptr);

    // Shift alone keeps the focus; a letter goes to the password and takes it back.
    TEST_CHECK(press(XKB_KEY_Tab).result == Result::Used);
    TEST_CHECK(press(XKB_KEY_Shift_L).result == Result::Ignored);
    TEST_CHECK(chrome.focusedArea() != nullptr);
    TEST_CHECK(press(XKB_KEY_A, KeyMod::Shift).result == Result::Ignored);
    TEST_CHECK(chrome.focusedArea() == nullptr);

    // The power menu by its keys. Enter with nothing chosen only closes it.
    state.menu = Menu::Power;
    state.items = {{"moon", "Sleep"}, {"refresh", "Restart"}, {"power", "Shut down"}};
    lay(state);
    TEST_CHECK(press(XKB_KEY_Return).result == Result::Close);
    TEST_CHECK((press(XKB_KEY_Down).hit == Hit{Target::Item, 0}));
    TEST_CHECK((press(XKB_KEY_Up).hit == Hit{Target::Item, 2}));
    state.hover = 2;
    lay(state);
    shot("power");
    TEST_CHECK((press(XKB_KEY_Down).hit == Hit{Target::Item, 0}));
    const AuthChrome::KeyAnswer off = press(XKB_KEY_Return);
    TEST_CHECK(off.result == Result::Press && (off.hit == Hit{Target::Item, 2}));
    TEST_CHECK(press(XKB_KEY_Escape).result == Result::Close);

    // The list has everybody, the first one too.
    state.menu = Menu::People;
    state.items.clear();
    state.hover = 0;
    lay(state);
    shot("people");
    const AuthChrome::KeyAnswer first = press(XKB_KEY_Return);
    TEST_CHECK(first.result == Result::Press && (first.hit == Hit{Target::Person, 0}));
    TEST_CHECK((press(XKB_KEY_End).hit == Hit{Target::Item, 3}));

    // One other person opens the list too, in both forms of the corner, and a desktop with one session, one layout and no battery shows less.
    AuthChrome::State little = full();
    little.people.resize(1);
    little.sessionLabel.clear();
    little.layoutLabel.clear();
    little.batteryGlyph.clear();
    little.batteryText.clear();
    lay(little);
    shot("little");
    TEST_CHECK((across(chrome, sw, y) == std::vector<Hit>{{Target::People, -1}, {Target::Keyboard, -1}, {Target::Power, -1}}));
    TEST_CHECK(accessibleGaps(root).empty());
    for (const bool row : {true, false}) {
      little.row = row;
      little.menu = Menu::None;
      little.hover = -1;
      lay(little);
      TEST_CHECK((chrome.hitTest(48.0F, sh - 44.0F) == Hit{Target::People, -1}));
      little.menu = Menu::People;
      little.hover = 0;
      lay(little);
      shot(row ? "one-person" : "one-person-corner");
      TEST_CHECK((chrome.hitTest(60.0F, sh - 100.0F) == Hit{Target::Person, 0}));
      TEST_CHECK((press(XKB_KEY_Return).hit == Hit{Target::Person, 0}));
    }
    target.destroy();
  }
  return 0;
}
