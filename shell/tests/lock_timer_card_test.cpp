// Draws the lock screen's timer card offscreen, counting and ended. Measured on the drawn pixels: the text's ink and the
// ring share one centre line, and the space at both ends is the same. Also the answers' hit areas, what the card says
// with and without the name, an alarm that rings on the same card, and the trips over D-Bus.
// LOCK_TIMER_CARD_SHOTS=dir also writes each state there as raw RGBA (name-WxH.rgba).
#include "i18n/i18n_service.h"
#include "lock_notice/lock_alarm_wire.h"
#include "lock_notice/lock_timer_wire.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/rect_node.h"
#include "shell/lockscreen/lock_timer_card.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

using namespace std::chrono_literals;

namespace {

  constexpr float kScale = 4.0F;
  constexpr float kStageW = 440.0F;
  constexpr float kStageH = 176.0F;
  constexpr float kBottom = 160.0F; // the card ends here

  struct Picture {
    std::uint32_t w = 0;
    std::vector<std::uint8_t> pixels;
    [[nodiscard]] int brightness(int x, int y) const {
      const std::size_t i = (static_cast<std::size_t>(y) * w + static_cast<std::size_t>(x)) * 4;
      return (pixels[i] + pixels[i + 1] + pixels[i + 2]) / 3;
    }
  };

  // The rows (logical px) with ink in an area: brighter than the glass by half the way to white.
  std::pair<float, float> inkRows(const Picture& picture, const AuthRect& area) {
    int first = -1;
    int last = -1;
    for (int y = static_cast<int>(area.y * kScale); y < static_cast<int>(area.bottom() * kScale); ++y) {
      for (int x = static_cast<int>(area.x * kScale); x < static_cast<int>(area.right() * kScale); ++x) {
        if (picture.brightness(x, y) > 110) {
          first = first < 0 ? y : first;
          last = y;
          break;
        }
      }
    }
    return {static_cast<float>(first) / kScale, static_cast<float>(last + 1) / kScale};
  }

  std::vector<std::string> texts(const Node& node) {
    std::vector<std::string> out;
    for (const auto& child : node.children()) {
      if (!child->visible()) {
        continue;
      }
      if (const auto* label = dynamic_cast<const Label*>(child.get()); label != nullptr) {
        out.push_back(label->text());
      } else {
        const auto inner = texts(*child);
        out.insert(out.end(), inner.begin(), inner.end());
      }
    }
    return out;
  }

} // namespace

TEST_MAIN(lock_timer_card) {
  ::setenv("TZ", "UTC", 1);
  i18n::Service::instance().init("en");

  // Over D-Bus: every field comes back, and a state from a newer shell leaves only that timer out.
  const countdown::Item tea{
      .id = 7, .name = "Tea", .state = countdown::State::Running, .total = 10min, .left = 0ms,
      .end = {.boot = 5h + 10min, .wall = std::chrono::seconds(1798036200)}
  };
  auto wire = lock_timer_wire::encode({tea, tea});
  wire[1].get<2>() = 9;
  const auto back = lock_timer_wire::decode(wire);
  TEST_CHECK(back.size() == 1);
  TEST_CHECK(back[0].id == 7 && back[0].name == "Tea" && back[0].state == tea.state && back[0].total == tea.total);
  TEST_CHECK(back[0].end.boot == tea.end.boot && back[0].end.wall == tea.end.wall);

  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  ScaledRenderer renderer(context, kScale);
  RenderTarget target;
  target.createOffscreen(context);
  const char* shots = std::getenv("LOCK_TIMER_CARD_SHOTS");
  {
    Node root;
    root.setSize(kStageW, kStageH);
    auto wallpaper = std::make_unique<RectNode>();
    wallpaper->setSize(kStageW, kStageH);
    wallpaper->setStyle(RoundedRectStyle{.fill = rgbaHex(0x10253DFF)});
    root.addChild(std::move(wallpaper));
    LockTimerCard card;
    card.build(root);
    countdown::Clock now{.boot = 5h + 3min + 48s, .wall = std::chrono::seconds(1798035828)};

    const auto draw = [&](const std::string& name) {
      card.layout(renderer, kStageW * 0.5F, kBottom, 1.0F, now);
      const auto w = static_cast<std::uint32_t>(kStageW * kScale);
      const auto h = static_cast<std::uint32_t>(kStageH * kScale);
      target.setContentScale(kScale);
      target.setLogicalSize(static_cast<std::uint32_t>(kStageW), static_cast<std::uint32_t>(kStageH));
      target.resize(w, h);
      TEST_CHECK(context.renderScene(target, &root));
      Picture picture{.w = w, .pixels = std::vector<std::uint8_t>(std::size_t{w} * h * 4)};
      TEST_CHECK(context.readPixels(target, picture.pixels));
      if (shots != nullptr) {
        std::ofstream(std::filesystem::path(shots) / std::format("{}-{}x{}.rgba", name, w, h), std::ios::binary)
            .write(
                reinterpret_cast<const char*>(picture.pixels.data()), static_cast<std::streamsize>(picture.pixels.size())
            );
      }
      return picture;
    };
    // The text's ink around `middle`, for a name without letters that hang below the line.
    const auto centred = [](const Picture& picture, const AuthRect& area, float middle) {
      const auto [top, bottom] = inkRows(picture, area);
      const float off = (top + bottom) * 0.5F - middle;
      if (std::abs(off) > 0.75F) {
        std::fprintf(stderr, "ink %.2f to %.2f, %.2f off the middle %.2f\n", top, bottom, off, middle);
      }
      return top > 0.0F && std::abs(off) <= 0.75F;
    };

    // None: no card and no room for one.
    draw("0-none");
    TEST_CHECK(card.blockHeight() == 0.0F && texts(root).empty() && !card.nextChange(now).has_value());

    // Counting, 196 wide with 12 around a ring of 32.
    LockTimerCard::State state{.timer = tea, .showName = true, .timeFormat = "{:%H:%M}"};
    card.setState(state);
    TEST_CHECK(card.blockHeight() == 32.0F + 56.0F);
    const Picture counting = draw("1-counting");
    TEST_CHECK((texts(root) == std::vector<std::string>{"6:12", "Tea"}));
    TEST_CHECK(card.nextChange(now) == 1000ms);
    const float left = (kStageW - 196.0F) * 0.5F;
    const float ringMiddle = kBottom - 56.0F * 0.5F;
    TEST_CHECK(centred(counting, {left + 12.0F + 32.0F + 8.0F, kBottom - 55.0F, 120.0F, 54.0F}, ringMiddle));
    TEST_CHECK(card.hitTest(kStageW * 0.5F, ringMiddle) == LockTimerCard::Hit::None);

    // Without the name its length stands there; paused and with others behind it.
    state.showName = false;
    state.more = 2;
    card.setState(state);
    draw("2-hidden-name");
    TEST_CHECK((texts(root) == std::vector<std::string>{"6:12", "10 minutes, 2 more"}));
    // A name longer than the card ends in dots on its one line.
    state.showName = true;
    state.timer->name = "Bread and cake for lunch";
    card.setState(state);
    TEST_CHECK(centred(draw("5-long"), {left + 12.0F + 32.0F + 8.0F, kBottom - 55.0F, 120.0F, 54.0F}, ringMiddle));
    state.timer->name = "Tea";
    state.more = 0;
    state.timer->state = countdown::State::Paused;
    state.timer->left = 6min + 12s;
    card.setState(state);
    draw("3-paused");
    TEST_CHECK((texts(root) == std::vector<std::string>{"6:12", "Tea, paused"}));
    TEST_CHECK(!card.nextChange(now).has_value());

    // Ended: 400 wide with 16 all round, and two equal buttons that answer.
    state.timer->state = countdown::State::Done;
    card.setState(state);
    TEST_CHECK(card.blockHeight() == 32.0F + 136.0F);
    const Picture ended = draw("4-ended");
    const auto said = texts(root);
    TEST_CHECK(said.size() == 4 && said[0] == "Time’s up" && said[1] == "Tea, ended at 14:30");
    TEST_CHECK(said[2] == "Stop" && said[3] == "+1 min");
    const float top = kBottom - 136.0F;
    // As far as "Tea": the comma after it hangs below the line.
    TEST_CHECK(centred(ended, {20.0F + 16.0F + 48.0F + 8.0F, top + 2.0F, 24.0F, 76.0F}, top + 16.0F + 24.0F));
    const float buttonY = kBottom - 16.0F - 20.0F;
    TEST_CHECK(card.hitTest(20.0F + 16.0F, buttonY) == LockTimerCard::Hit::Stop);
    TEST_CHECK(card.hitTest(20.0F + 15.0F, buttonY) == LockTimerCard::Hit::None);
    TEST_CHECK(card.hitTest(kStageW * 0.5F, buttonY) == LockTimerCard::Hit::None);
    TEST_CHECK(card.hitTest(420.0F - 17.0F, buttonY) == LockTimerCard::Hit::Later);
    TEST_CHECK(card.hitTest(420.0F - 15.0F, buttonY) == LockTimerCard::Hit::None);
    TEST_CHECK(card.hitTest(100.0F, kBottom - 2.0F) == LockTimerCard::Hit::None);

    // An alarm that rings goes before the timer: its name only when names may show, and its own second answer.
    const std::vector<LockAlarm> rings{{.id = 4, .name = "Wake up", .time = state.timer->end.wall, .snooze = 9}};
    TEST_CHECK(lock_alarm_wire::decode(lock_alarm_wire::encode(rings)) == rings);
    state.alarm = rings.front();
    card.setState(state);
    TEST_CHECK(card.blockHeight() == 32.0F + 136.0F && card.shown() && !card.nextChange(now).has_value());
    const Picture alarm = draw("6-alarm");
    TEST_CHECK((texts(root) == std::vector<std::string>{"Wake up", "14:30", "Stop", "Snooze 9 min"}));
    TEST_CHECK(centred(alarm, {20.0F + 16.0F + 48.0F + 8.0F, top + 2.0F, 24.0F, 76.0F}, top + 16.0F + 24.0F));
    TEST_CHECK(card.hitTest(420.0F - 17.0F, buttonY) == LockTimerCard::Hit::Later);
    // Without a snooze Stop has the whole width.
    state.showName = false;
    state.alarm->snooze = 0;
    card.setState(state);
    draw("7-alarm-hidden-name");
    TEST_CHECK((texts(root) == std::vector<std::string>{"Alarm", "14:30", "Stop"}));
    TEST_CHECK(card.hitTest(420.0F - 17.0F, buttonY) == LockTimerCard::Hit::Stop);
    state.alarm.reset();
    now.boot += 1h;
  }
  target.destroy();
  return 0;
}
