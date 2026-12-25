// Draws the calendar's timer card offscreen in each of its states and presses its buttons. The parts of a row share one
// centre line and the card has the same space at both ends.
// TIMER_CARD_SHOTS=dir also writes each state there as raw RGBA (name-WxH.rgba), dark and light.
#include "shell/calendar_panel/timer_card.h"

#include "config/config_service.h"
#include "core/deferred_call.h"
#include "countdown/countdown_service.h"
#include "i18n/i18n_service.h"
#include "notification/notification_manager.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/accessible.h"
#include "render/scene/countdown_ring_node.h"
#include "render/scene/input_area.h"
#include "tests/async_file_wait.h"
#include "tests/test_check.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

using namespace std::chrono_literals;

namespace {

  constexpr float kScale = 3.0F;
  constexpr float kWidth = 320.0F;

  void runDeferred() {
    for (const auto& call : DeferredCall::takePending()) {
      call();
    }
  }

  void collect(const Node& node, std::vector<Button*>& buttons, std::vector<std::string>& texts) {
    for (const auto& child : node.children()) {
      if (auto* button = dynamic_cast<Button*>(child.get()); button != nullptr) {
        buttons.push_back(button);
      } else if (const auto* label = dynamic_cast<const Label*>(child.get()); label != nullptr) {
        texts.push_back(label->text());
      }
      if (dynamic_cast<const Button*>(child.get()) == nullptr) {
        collect(*child, buttons, texts);
      }
    }
  }

  const CountdownRingNode* findRing(const Node& node) {
    if (const auto* ring = dynamic_cast<const CountdownRingNode*>(&node); ring != nullptr) {
      return ring;
    }
    for (const auto& child : node.children()) {
      if (const CountdownRingNode* ring = findRing(*child); ring != nullptr) {
        return ring;
      }
    }
    return nullptr;
  }

  void press(Button& button) {
    InputArea* area = accessibleInputSource(button);
    TEST_CHECK(area != nullptr && area->activate());
  }

} // namespace

int main() {
  const auto root = std::filesystem::temp_directory_path() / std::format("andromeda-timer-card-{}", ::getpid());
  std::filesystem::create_directories(root / "state");
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("TZ", "UTC", 1);
  i18n::Service::instance().init("en");

  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  ScaledRenderer renderer(context, kScale);
  RenderTarget target;
  target.createOffscreen(context);
  const char* shots = std::getenv("TIMER_CARD_SHOTS");

  {
    // 14:20:00 on a fixed day, so the pictures are the same each time.
    countdown::Clock clock{.boot = 5h, .wall = std::chrono::seconds(1798035600)};
    ConfigService config;
    NotificationManager notifications;
    CountdownService timers(config, notifications);
    timers.initialize({.ring = [] {}, .clock = [&clock] { return clock; }});
    int refreshed = 0;
    int other = 0;
    TimerCard card(timers, {.refresh = [&refreshed] { ++refreshed; }, .redraw = [] {}, .other = [&other] { ++other; }});
    const auto node = card.create(1.0F);
    // Once, as the calendar does: the fill stays through every change of the rows.
    node->setFill(colorSpecFromRole(ColorRole::SolidRegular));
    node->setRadius(Tokens::radiusR24);
    card.setActive(true);

    // What is drawn in a button with words stands in its middle, to 1.5 px (a symbol has an empty edge in its box).
    const auto checkButtons = [&](const std::vector<std::uint8_t>& pixels, std::uint32_t w) {
      std::vector<Button*> all;
      std::vector<std::string> ignored;
      bool bad = false;
      collect(*node, all, ignored);
      for (const Button* button : all) {
        if (button->width() < button->height() + 4.0F) {
          continue; // a round one
        }
        float x = 0.0F;
        float y = 0.0F;
        Node::absolutePosition(button, x, y);
        const auto shade = [&](int px, int py) {
          const std::size_t i = (static_cast<std::size_t>(py) * w + static_cast<std::size_t>(px)) * 4;
          return (pixels[i] + pixels[i + 1] + pixels[i + 2]) / 3;
        };
        const int left = static_cast<int>((x + 8.0F) * kScale);
        const int right = static_cast<int>((x + button->width() - 8.0F) * kScale);
        const int fill = shade(left, static_cast<int>((y + button->height() * 0.5F) * kScale));
        int first = -1;
        int last = -1;
        for (int px = left; px < right; ++px) {
          for (int py = static_cast<int>((y + 8.0F) * kScale); py < static_cast<int>((y + button->height() - 8.0F) * kScale); ++py) {
            if (std::abs(shade(px, py) - fill) > 60) {
              first = first < 0 ? px : first;
              last = px;
              break;
            }
          }
        }
        const float before = static_cast<float>(first) / kScale - x;
        const float after = x + button->width() - static_cast<float>(last + 1) / kScale;
        if (first < 0 || std::abs(before - after) > 3.0F) {
          std::fprintf(stderr, "x %.0f y %.0f: %.1f px before the ink and %.1f after\n", x, y, before, after);
          bad = true;
        }
      }
      TEST_CHECK(!bad);
    };

    const auto draw = [&](const std::string& name) {
      runDeferred();
      node->setSize(kWidth, 0.0F);
      node->layout(renderer);
      TEST_CHECK(std::abs(node->width() - kWidth) < 0.5F && node->height() > 0.0F);
      for (const bool light : {false, true}) {
        setPalette(tokenPalette(light));
        node->layout(renderer);
        const auto w = static_cast<std::uint32_t>(kWidth * kScale);
        const auto h = static_cast<std::uint32_t>(std::ceil(node->height()) * kScale);
        target.setContentScale(kScale);
        target.setLogicalSize(static_cast<std::uint32_t>(kWidth), static_cast<std::uint32_t>(std::ceil(node->height())));
        target.resize(w, h);
        TEST_CHECK(context.renderScene(target, node.get()));
        std::vector<std::uint8_t> pixels(std::size_t{w} * h * 4);
        TEST_CHECK(context.readPixels(target, pixels));
        const std::size_t edge = (std::size_t{h / 2} * w + static_cast<std::size_t>(4.0F * kScale)) * 4;
        TEST_CHECK(pixels[edge + 3] == 255);
        checkButtons(pixels, w);
        if (shots == nullptr) {
          continue;
        }
        std::ofstream(
            std::filesystem::path(shots) / std::format("{}-{}-{}x{}.rgba", name, light ? "light" : "dark", w, h),
            std::ios::binary
        ).write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      }
    };
    std::vector<Button*> buttons;
    std::vector<std::string> texts;
    const auto look = [&] {
      buttons.clear();
      texts.clear();
      collect(*node, buttons, texts);
    };

    // None: four lengths, and one of the user's own that search takes.
    draw("1-none");
    look();
    TEST_CHECK(buttons.size() == 5 && texts == std::vector<std::string>{"Timer"});
    press(*buttons.back());
    TEST_CHECK(other == 1 && timers.timers().empty());
    press(*buttons[1]);
    TEST_CHECK(timers.timers().sorted().front().total == 10min);
    runDeferred();
    TEST_CHECK(refreshed == 1);
    TEST_CHECK(timers.stop(timers.timers().sorted().front().id));

    // One: its time, name and end, and its buttons.
    (void)timers.start(10min, "Tea");
    clock.boot += 3min + 48s;
    clock.wall += 3min + 48s;
    draw("2-one");
    look();
    TEST_CHECK((texts == std::vector<std::string>{"6:12", "Tea, ends at " + timers.endText(timers.timers().sorted().front())}));
    TEST_CHECK(buttons.size() == 4);
    press(*buttons[1]);
    draw("3-paused");
    look();
    TEST_CHECK((texts == std::vector<std::string>{"6:12", "Tea, paused"}));
    // A panel builds the card first and then puts it on its surface, whose ink may be the other one.
    for (const PaletteTone tone : {PaletteTone::Dark, PaletteTone::Light}) {
      TimerCard paused(timers, {.refresh = [] {}, .redraw = [] {}, .other = [] {}});
      auto loose = paused.create(1.0F);
      paused.setActive(true);
      Node surface;
      surface.setPaletteTone(tone);
      const Node* shown = surface.addChild(std::move(loose));
      const CountdownRingNode* ring = findRing(*shown);
      TEST_CHECK(ring != nullptr && ring->style().color == resolveColorSpec(colorSpecFromRole(ColorRole::Label2), ring));
      paused.setActive(false);
    }
    press(*buttons[1]);
    runDeferred();

    // More: the next to end first, a row for each other one, and the lengths behind the plus.
    (void)timers.start(45min, "Laundry for the whole weekend and the guests");
    (void)timers.start(64min, "");
    draw("4-more");
    look();
    TEST_CHECK(texts.size() == 6 && texts[2].starts_with("Laundry") && texts[3].starts_with("45:00, ends at "));
    TEST_CHECK(texts[4] == "1 hour 4 minutes" && texts[5].starts_with("1h 04, ends at "));
    press(*buttons.front());
    draw("5-new");
    look();
    TEST_CHECK(buttons.size() == 13);
    press(*buttons[4]); // 5 min
    runDeferred();
    TEST_CHECK(timers.timers().sorted().front().total == 5min);

    // Ended: the answers.
    clock.boot += 5min;
    clock.wall += 5min;
    timers.onSystemResumed();
    draw("6-ended");
    look();
    TEST_CHECK(texts.front() == "Time’s up");
    press(*buttons[1]); // Stop
    runDeferred();
    TEST_CHECK(timers.timers().sorted().front().name == "Tea");
    TEST_CHECK(waitFileWritten(root / "state" / "andromeda" / "shell" / "state.toml"));
    card.setActive(false);
  }
  target.destroy();
  removeTestDir(root);
}
