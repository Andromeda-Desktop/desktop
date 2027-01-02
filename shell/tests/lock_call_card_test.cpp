// Draws the lock screen's call card offscreen: a call on a phone can only be declined here, one in an app of this
// computer also answered, both once it is unlocked. Checks what the card says, where its buttons are, and the trip over
// D-Bus. LOCK_CALL_CARD_SHOTS=dir also writes each state there as raw RGBA (name-WxH.rgba).
#include "i18n/i18n_service.h"
#include "lock_notice/lock_call_wire.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/rect_node.h"
#include "shell/lockscreen/lock_call_card.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/label.h"

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

namespace {

  constexpr float kScale = 2.0F;
  constexpr float kStageW = 440.0F;
  constexpr float kStageH = 176.0F;
  constexpr float kBottom = 160.0F;

  void texts(const Node& node, std::vector<std::string>& out) {
    for (const auto& child : node.children()) {
      if (!child->visible()) {
        continue;
      }
      if (const auto* label = dynamic_cast<const Label*>(child.get()); label != nullptr) {
        out.push_back(label->text());
      }
      texts(*child, out);
    }
  }

} // namespace

TEST_MAIN(lock_call_card) {
  i18n::Service::instance().init("en");
  const std::vector<LockCall> calls{
      {.id = 7, .caller = "Maya Rai", .app = "WhatsApp"}, {.id = 8, .caller = "", .app = "Tox", .declines = false}
  };
  TEST_CHECK(lock_call_wire::decode(lock_call_wire::encode(calls)) == calls);

  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  ScaledRenderer renderer(context, kScale);
  RenderTarget target;
  target.createOffscreen(context);
  {
    Node root;
    root.setSize(kStageW, kStageH);
    auto wallpaper = std::make_unique<RectNode>();
    wallpaper->setSize(kStageW, kStageH);
    wallpaper->setStyle(RoundedRectStyle{.fill = rgbaHex(0x10253DFF)});
    root.addChild(std::move(wallpaper));
    LockCallCard card;
    card.build(root);

    const auto draw = [&](const std::string& name) {
      card.layout(renderer, kStageW * 0.5F, kBottom, 1.0F);
      const auto w = static_cast<std::uint32_t>(kStageW * kScale);
      const auto h = static_cast<std::uint32_t>(kStageH * kScale);
      target.setContentScale(kScale);
      target.setLogicalSize(static_cast<std::uint32_t>(kStageW), static_cast<std::uint32_t>(kStageH));
      target.resize(w, h);
      TEST_CHECK(context.renderScene(target, &root));
      if (const char* shots = std::getenv("LOCK_CALL_CARD_SHOTS"); shots != nullptr) {
        std::vector<std::uint8_t> pixels(std::size_t{w} * h * 4);
        TEST_CHECK(context.readPixels(target, pixels));
        std::ofstream(std::filesystem::path(shots) / std::format("{}-{}x{}.rgba", name, w, h), std::ios::binary)
            .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      }
      std::vector<std::string> said;
      texts(root, said);
      return said;
    };
    const float buttons = kBottom - 16.0F - 20.0F;
    const float left = kStageW * 0.5F - 90.0F;
    const float right = kStageW * 0.5F + 90.0F;

    TEST_CHECK(draw("0-none").empty() && !card.declineHit(left, buttons) && !card.answerHit(right, buttons));

    card.setState({.deviceId = "phone", .title = "Maya Rai", .detail = "Pixel"});
    TEST_CHECK((draw("1-phone") == std::vector<std::string>{"Maya Rai", "Pixel", "Decline", "Answer on phone"}));
    TEST_CHECK(card.declineHit(left, buttons) && !card.answerHit(right, buttons));

    card.setState({.appCall = 7, .title = "Maya Rai", .detail = "WhatsApp"});
    TEST_CHECK((draw("2-app") == std::vector<std::string>{"Maya Rai", "WhatsApp", "Decline", "Answer"}));
    TEST_CHECK(card.declineHit(left, buttons) && card.answerHit(right, buttons));
    TEST_CHECK(!card.declineHit(right, buttons) && !card.answerHit(left, buttons));

    card.setState({.appCall = 8, .title = "Incoming call", .detail = "Tox", .declines = false});
    TEST_CHECK((draw("4-app-no-decline") == std::vector<std::string>{"Incoming call", "Tox", "Answer"}));
    TEST_CHECK(card.answerHit(left, buttons) && card.answerHit(right, buttons) && !card.declineHit(left, buttons));

    card.setState({});
    TEST_CHECK(draw("3-gone").empty() && !card.answerHit(right, buttons));
  }
  return 0;
}
