// The timers of the user in the bar's three forms (pill, capsule, place): what each says, and offscreen that its parts sit
// right: the round lead as far from its end as the button from the other, and lead, words and button on one middle line.
// LIVE_TIMER_SHOTS=dir also writes each state there as raw RGBA (name-WxH.rgba), dark and light.
#include "i18n/i18n_service.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "shell/live_activity/live_running_face.h"
#include "shell/live_activity/live_place_view.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <string>
#include <vector>

using namespace std::chrono_literals;

namespace {

  constexpr float kScale = 4.0F;
  constexpr float kWidth = 160.0F;

  countdown::Item timer(std::string name, countdown::State state, std::chrono::milliseconds left, std::chrono::milliseconds total) {
    countdown::Item item{.id = 1, .name = std::move(name), .state = state, .total = total};
    const countdown::Clock now = countdown::Clock::now();
    if (state == countdown::State::Paused) {
      item.left = left;
    } else if (state == countdown::State::Running) {
      item.end = {.boot = now.boot + left - 200ms, .wall = now.wall + left - 200ms}; // the text stands for 800 ms more
    } else {
      item.end = now;
    }
    return item;
  }

  LiveActivity activity(countdown::Item first, std::size_t count = 1) {
    const bool done = first.state == countdown::State::Done;
    const bool paused = first.state == countdown::State::Paused;
    return LiveActivity{
        .key = "timer",
        .glyph = done ? "bell-ringing" : "hourglass",
        .title = "Tea",
        .subtitle = "Ends at 14:26",
        .actionGlyph = done ? "check" : paused ? "player-play" : "player-pause",
        .action = [] {},
        .timers = LiveActivity::Timers{.first = std::move(first), .count = count},
        .panel = "timer",
    };
  }

  // The bounds, in logical px, of what differs from the fill between two columns.
  struct Ink {
    float left = -1.0F;
    float right = -1.0F;
    float top = -1.0F;
    float bottom = -1.0F;
    [[nodiscard]] float middle() const { return (top + bottom) * 0.5F; }
  };

} // namespace

TEST_MAIN(live_timer_face) {
  i18n::Service::instance().init("en");
  using countdown::State;

  // What it says.
  const LiveActivity tea = activity(timer("Tea", State::Running, 372s, 600s));
  LivePlaceFace face = runningPillFace(tea);
  TEST_CHECK(face.title == "Tea" && face.subtitle == "6:12" && face.actionGlyph == "player-pause" && face.opens);
  TEST_CHECK(face.progress.has_value() && std::abs(*face.progress - 0.62F) < 0.01F && face.ringText.empty() && !face.paused);
  face = runningPlaceFace(tea);
  TEST_CHECK(face.title == "Tea" && face.subtitle == "6:12 left");
  face = runningPillFace(activity(timer("", State::Running, 372s, 600s)));
  TEST_CHECK(face.title == "6:12" && face.subtitle.empty());
  face = runningPlaceFace(activity(timer("", State::Running, 372s, 600s)));
  TEST_CHECK(face.title == "Timer" && face.subtitle == "6:12 left");
  face = runningPillFace(activity(timer("Tea", State::Running, 372s, 600s), 2));
  TEST_CHECK(face.ringText == "2");
  face = runningPillFace(activity(timer("Bread", State::Running, 64min, 80min)));
  TEST_CHECK(face.title == "Bread" && face.subtitle == "1h 04");
  face = runningPillFace(activity(timer("Tea", State::Paused, 372s, 600s)));
  TEST_CHECK(face.paused && face.subtitle == "6:12" && face.actionGlyph == "player-play");
  TEST_CHECK(runningPlaceFace(activity(timer("Tea", State::Paused, 372s, 600s))).subtitle == "6:12 left");
  face = runningPillFace(activity(timer("Tea", State::Done, 0s, 600s), 2));
  TEST_CHECK(face.subtitle == "Done" && face.tone == LivePlaceFace::Tone::Alert && !face.progress.has_value());
  TEST_CHECK(face.actionGlyph == "check" && face.ringText.empty());

  // It is drawn again when its text changes, not before: each second, and each minute from an hour on.
  {
    const countdown::Clock now{.boot = 10h, .wall = 100h};
    LiveActivity item = activity(countdown::Item{.id = 1, .state = State::Running, .total = 2h});
    const auto next = [&](std::chrono::milliseconds left) {
      item.timers->first.end = {.boot = now.boot + left, .wall = now.wall + left};
      return live_activity::untilNextText(item, now);
    };
    using Times = std::initializer_list<std::chrono::milliseconds>;
    for (const auto left : Times{372s, 5300ms, 1s, 1h + 500ms, 1h + 4min, 1h + 4min + 30500ms, 2h - 1ms}) {
      const auto wait = next(left);
      TEST_CHECK(wait.has_value() && *wait > 0ms);
      const std::string shown = countdown::clockText(left);
      TEST_CHECK(countdown::clockText(left - *wait + 1ms) == shown || *wait == 20ms);
      TEST_CHECK(countdown::clockText(left - *wait) != shown);
    }
    item.timers->first.state = State::Paused;
    TEST_CHECK(!next(60s).has_value());
    item.timers->first.state = State::Done;
    TEST_CHECK(!next(60s).has_value());
    item.timers.reset();
    TEST_CHECK(!live_activity::untilNextText(item, now).has_value());
  }

  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  ScaledRenderer renderer(context, kScale);
  RenderTarget target;
  target.createOffscreen(context);
  const char* shots = std::getenv("LIVE_TIMER_SHOTS");

  struct Look {
    const char* name;
    LivePlaceView::Form form;
    float height;
    float round; // the lead and the button
    float lead;  // from the start to the round lead
    float inset; // from the end to the button
  };
  struct State_ {
    const char* name;
    LiveActivity item;
    std::size_t more = 0;
  };
  const std::vector<State_> states{
      {"1-running", tea},
      {"2-two", activity(timer("Tea", State::Running, 372s, 600s), 2)},
      {"3-paused", activity(timer("Tea", State::Paused, 372s, 600s))},
      {"4-hour", activity(timer("Bread", State::Running, 64min, 80min))},
      {"5-no-name", activity(timer("", State::Running, 372s, 600s))},
      {"6-done", activity(timer("Tea", State::Done, 0s, 600s))},
      {"7-long", activity(timer("Laundry for the guests", State::Running, 2292s, 2700s))},
      {"8-waiting", activity(timer("Tea", State::Running, 372s, 600s)), 1},
      {"9-twelve", activity(timer("Tea", State::Running, 372s, 600s), 12)},
  };
  bool bad = false;
  for (const Look& look : {
           Look{"pill", LivePlaceView::Form::Pill, 32.0F, 24.0F, 4.0F, 4.0F},
           Look{"capsule", LivePlaceView::Form::Capsule, 24.0F, 20.0F, 2.0F, 2.0F},
           Look{"place", LivePlaceView::Form::Place, 40.0F, 24.0F, 8.0F, 6.0F},
       }) {
    for (const State_& state : states) {
      LivePlaceView view(1.0F, {}, look.form);
      face = look.form == LivePlaceView::Form::Place ? runningPlaceFace(state.item) : runningPillFace(state.item);
      face.more = state.more;
      (void)view.show(face);
      auto back = ui::box({.fill = colorSpecFromRole(ColorRole::SolidRegular), .width = kWidth, .height = look.height});
      back->setSize(kWidth, look.height);
      back->addChild(view.takeRoot());
      for (const bool light : {false, true}) {
        setPalette(tokenPalette(light));
        view.layout(renderer, 0.0F, kWidth, look.height);
        const auto w = static_cast<std::uint32_t>(kWidth * kScale);
        const auto h = static_cast<std::uint32_t>(look.height * kScale);
        target.setContentScale(kScale);
        target.setLogicalSize(static_cast<std::uint32_t>(kWidth), static_cast<std::uint32_t>(look.height));
        target.resize(w, h);
        TEST_CHECK(context.renderScene(target, back.get()));
        std::vector<std::uint8_t> pixels(std::size_t{w} * h * 4);
        TEST_CHECK(context.readPixels(target, pixels));
        if (shots != nullptr) {
          std::ofstream(
              std::filesystem::path(shots)
                  / std::format("{}-{}-{}-{}x{}.rgba", look.name, state.name, light ? "light" : "dark", w, h),
              std::ios::binary
          ).write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
        }
        const auto shade = [&](std::uint32_t px, std::uint32_t py) {
          const std::size_t i = (std::size_t{py} * w + px) * 4;
          return (pixels[i] + pixels[i + 1] + pixels[i + 2]) / 3;
        };
        // The plain fill of the place, taken above its words where nothing is drawn.
        const int fill = shade(w / 2, 3);
        const auto ink = [&](float from, float to, int least) {
          Ink out;
          for (auto px = static_cast<std::uint32_t>(from * kScale); px < static_cast<std::uint32_t>(to * kScale); ++px) {
            for (std::uint32_t py = 2; py + 2 < h; ++py) {
              if (std::abs(shade(px, py) - fill) < least) {
                continue;
              }
              const float x = static_cast<float>(px) / kScale;
              const float y = static_cast<float>(py) / kScale;
              // Its ends at half height: a capsule's own rounded ends stand in the corners.
              if (std::abs(y - look.height * 0.5F) < 4.0F) {
                out.left = out.left < 0.0F ? x : out.left;
                out.right = x + 1.0F / kScale;
              }
              out.top = out.top < 0.0F ? y : std::min(out.top, y);
              out.bottom = std::max(out.bottom, y + 1.0F / kScale);
            }
          }
          return out;
        };
        const auto check = [&](bool good, const char* what, float is, float wanted) {
          if (!good) {
            std::fprintf(stderr, "%s %s %s: %s is %.2f, wanted %.2f\n", look.name, state.name, light ? "light" : "dark", what, is, wanted);
            bad = true;
          }
        };
        const float middle = look.height * 0.5F;
        const Ink lead = ink(look.lead - 1.0F, look.lead + look.round + 1.0F, 8);
        const Ink button = ink(kWidth - 34.0F, kWidth - look.inset + 1.0F, 8);
        check(std::abs(lead.left - look.lead) <= 0.75F, "the lead's start", lead.left, look.lead);
        check(std::abs(lead.middle() - middle) <= 0.5F, "the lead's middle", lead.middle(), middle);
        check(std::abs(kWidth - button.right - look.inset) <= 0.5F, "the button's end", kWidth - button.right, look.inset);
        check(std::abs(button.middle() - middle) <= 0.5F, "the button's middle", button.middle(), middle);
        // One line of words without a letter that hangs below it stands on the same middle.
        if (look.form != LivePlaceView::Form::Place && !face.title.starts_with("Laundry")) {
          const Ink words = ink(look.lead + look.round + 4.0F, kWidth - look.inset - look.round - 4.0F, 60);
          check(words.top > 0.0F && std::abs(words.middle() - middle) <= 0.75F, "the words' middle", words.middle(), middle);
          const float before = words.left - look.lead - look.round;
          const float after = kWidth - look.inset - look.round - words.right;
          check(std::abs(before - after) <= 2.0F, "the space before the words", before, after);
        }
      }
    }
  }
  target.destroy();
  TEST_CHECK(!bad);
  return 0;
}
