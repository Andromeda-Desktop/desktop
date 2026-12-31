#include "i18n/i18n_service.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "shell/osk/osk_model.h"
#include "shell/osk/osk_view.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/image.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <linux/input-event-codes.h>
#include <memory>
#include <string>
#include <vector>

// Draws the on-screen keyboard in both designs and looks, and checks what the picture may and may not show while a
// password is typed. OSK_SHOTS=<dir> also writes each frame; OSK_WALL=<picture> puts it over a wallpaper.
namespace {

  constexpr std::uint32_t kW = 1280;
  constexpr std::uint32_t kH = 800;

  using Pixels = std::vector<std::uint8_t>;

  Pixels draw(RenderContext& context, OskModel& model, const OskView::Mode& mode, const std::string& name) {
    RenderTarget target;
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    target.setLogicalSize(kW, kH);
    target.resize(kW, kH);
    Pixels pixels(std::size_t{kW} * kH * 4);
    {
      AnimationManager animations;
      Node root;
      root.setSize(kW, kH);
      if (const char* wall = std::getenv("OSK_WALL"); wall != nullptr) {
        auto image = std::make_unique<Image>();
        image->setFit(ImageFit::Cover);
        (void)image->load(target.renderer(), wall);
        image->setSize(kW, kH);
        root.addChild(std::move(image));
      }
      OskView view;
      view.build(root, animations);
      view.setOpen(true);
      const OskBoard& board = model.board();
      view.layout(
          target.renderer(), model, (static_cast<float>(kW) - board.w) * 0.5F, static_cast<float>(kH) - 8.0F - board.h,
          1.0F, mode
      );
      (void)context.renderScene(target, &root);
      TEST_CHECK(context.readPixels(target, pixels));
      if (const char* dir = std::getenv("OSK_SHOTS"); dir != nullptr) {
        std::ofstream(std::string(dir) + "/" + name + ".rgba", std::ios::binary)
            .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      }
    }
    target.destroy();
    return pixels;
  }

  void press(OskModel& model, std::uint32_t code, OskAction action, char32_t character = 0) {
    for (const OskKey& key : model.board().keys) {
      if (key.code == code && key.action == action && key.character == character) {
        TEST_CHECK(model.press(1, key.x + 4.0F, key.y + 4.0F, {}));
        return;
      }
    }
    TEST_CHECK(false);
  }

  // The fill of a key, left of its legend.
  std::vector<std::uint8_t> fillOf(const Pixels& pixels, const OskModel& model, std::uint32_t code, OskAction action) {
    const OskBoard& board = model.board();
    const auto key = std::ranges::find_if(board.keys, [&](const OskKey& k) {
      return k.code == code && k.action == action && k.character == 0;
    });
    TEST_CHECK(key != board.keys.end());
    const auto x = static_cast<std::size_t>((static_cast<float>(kW) - board.w) * 0.5F + key->x + 5.0F);
    const auto y = static_cast<std::size_t>(static_cast<float>(kH) - 8.0F - board.h + key->y + key->h * 0.5F);
    const auto at = pixels.begin() + static_cast<std::ptrdiff_t>((y * kW + x) * 4);
    return {at, at + 4};
  }

} // namespace

TEST_MAIN(osk_render) {
  // The keyboard stands still at its place in every picture.
  MotionService::instance().setEnabled(false);
  i18n::Service::instance().init("en");
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);

  OskKeymap keymap;
  keymap.load({}, {"np"});
  for (const OskDesign design : {OskDesign::Deck, OskDesign::Pocket}) {
    for (const OskLook look : {OskLook::Soft, OskLook::Dots}) {
      const std::string base = std::string(design == OskDesign::Deck ? "deck" : "pocket")
          + (look == OskLook::Soft ? "-soft" : "-dots");
      OskModel model(keymap);
      model.setBoard(design, look, OskPlace::Lock);
      const Pixels rest = draw(context, model, {.quiet = true}, base + "-lock");
      TEST_CHECK(rest != Pixels(rest.size()));
      // While a password is typed, the picture with a letter held is the picture at rest, pixel for pixel.
      for (const std::uint32_t code : {KEY_K, KEY_Q, KEY_SPACE}) {
        press(model, code, OskAction::None);
        TEST_CHECK(draw(context, model, {.quiet = true}, base + "-lock-held") == rest);
        // In an app the key lights up.
        TEST_CHECK(draw(context, model, {}, base + "-held") != rest);
        model.release(1);
      }
      TEST_CHECK(draw(context, model, {.quiet = true}, base + "-lock") == rest);

      model.setBoard(design, look, OskPlace::App);
      press(model, KEY_K, OskAction::None);
      (void)draw(context, model, {}, base + "-app");
      (void)draw(context, model, {.light = true}, base + "-app-light");
      model.release(1);
      press(model, 0, OskAction::Language);
      model.release(1);
      (void)draw(context, model, {}, base + "-app-nepali");
      // The vowel signs around a held letter, with the finger on one of them.
      const auto now = OskModel::Clock::now();
      press(model, KEY_K, OskAction::None);
      model.tick(now + std::chrono::seconds(1));
      TEST_CHECK(model.ring().has_value());
      model.motion(1, model.ring()->x + OskModel::Ring::kSignRadius, model.ring()->y + 20.0F);
      TEST_CHECK(model.ring()->picked >= 0);
      (void)draw(context, model, {}, base + "-app-ring");
      model.release(1);
      TEST_CHECK(!model.ring().has_value());

      // The accents around a held English letter, one of them picked.
      press(model, 0, OskAction::Language);
      model.release(1);
      TEST_CHECK(model.layout() == 0);
      const Pixels letters = draw(context, model, {}, base + "-app-english");
      // Enter looks like the keys beside it. The accent is for a key that is on.
      const auto quiet = fillOf(letters, model, KEY_BACKSPACE, OskAction::None);
      TEST_CHECK(fillOf(letters, model, KEY_ENTER, OskAction::None) == quiet);
      TEST_CHECK(fillOf(letters, model, 0, OskAction::Shift) == quiet);
      press(model, 0, OskAction::Shift);
      model.release(1);
      TEST_CHECK(fillOf(draw(context, model, {}, base + "-app-shift"), model, 0, OskAction::Shift) != quiet);
      press(model, 0, OskAction::Shift);
      model.release(1);
      press(model, 0, OskAction::Shift);
      model.release(1);
      press(model, KEY_E, OskAction::None);
      model.tick(now + std::chrono::seconds(2));
      TEST_CHECK(model.ring().has_value() && model.ring()->kind == OskModel::Ring::Kind::Accents);
      model.motion(1, model.ring()->x + 60.0F, model.ring()->y - 60.0F);
      TEST_CHECK(model.ring()->picked >= 0);
      TEST_CHECK(draw(context, model, {}, base + "-app-accents") != letters);
      model.cancel(1);

      // The pads, and a PIN typed where nobody reads it off the screen.
      model.setField(OskPage::Number);
      const Pixels number = draw(context, model, {}, base + "-app-number");
      (void)draw(context, model, {.light = true}, base + "-app-number-light");
      TEST_CHECK(number != letters);
      model.setField(OskPage::Phone);
      TEST_CHECK(draw(context, model, {}, base + "-app-phone") != number);
      model.setField(OskPage::Pin);
      const Pixels pin = draw(context, model, {.quiet = true}, base + "-app-pin");
      press(model, 0, OskAction::None, U'5');
      TEST_CHECK(draw(context, model, {.quiet = true}, base + "-app-pin-held") == pin);
      model.release(1);
      model.setField(std::nullopt);
      model.showFieldPage();
      if (design == OskDesign::Deck) {
        press(model, 0, OskAction::Ctrl);
        model.release(1);
        (void)draw(context, model, {}, base + "-app-ctrl");
        press(model, 0, OskAction::Ctrl);
        model.release(1);
        press(model, 0, OskAction::Function);
        model.release(1);
        TEST_CHECK(draw(context, model, {}, base + "-app-function") != letters);
      }
      if (design == OskDesign::Pocket) {
        press(model, 0, OskAction::Symbols);
        model.release(1);
        (void)draw(context, model, {}, base + "-app-symbols");
      }
    }
  }
  return 0;
}
