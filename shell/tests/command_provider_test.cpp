#include "launcher/command_provider.h"

#include "core/deferred_call.h"
#include "i18n/i18n_service.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace {
  using launcher::typedValue;

  const LauncherResult* find(const std::vector<LauncherResult>& results, std::string_view id) {
    const auto it = std::ranges::find(results, id, &LauncherResult::id);
    return it == results.end() ? nullptr : &*it;
  }
} // namespace

TEST_MAIN(command_provider) {
  i18n::Service::instance().init("en");

  // A value is a whole number after a word, with or without a percent sign.
  TEST_CHECK(typedValue(" Volume 40 ").words == "volume" && typedValue("volume 40").value == 40.0);
  TEST_CHECK(typedValue("volume 40%").value == 40.0 && typedValue("volume 40 %").value == 40.0);
  TEST_CHECK(typedValue("screen brightness 5").words == "screen brightness");
  for (const auto* none : {"volume", "40", "40%", "volume 4x", "volume -4", "volume 4 now", "", "%"}) {
    TEST_CHECK(!typedValue(none).value.has_value());
  }

  std::vector<std::string> ran;
  std::vector<std::string> failed;
  bool refuse = false;
  std::optional<CommandProvider::Level> volume = CommandProvider::Level{.value = 65.0, .max = 100.0};
  CommandProvider provider({
      .run =
          [&](const std::string& action) {
            ran.push_back(action);
            return !refuse;
          },
      .level = [&](std::string_view id) { return id == "volume" ? volume : std::nullopt; },
      .compositor = {},
      .failed = [&](const std::string& title) { failed.push_back(title); },
  });

  // The row says what Enter will do; Enter does it and the launcher stays.
  auto typed = provider.query("volume 40%");
  TEST_CHECK(typed.front().title == "Set Volume to 40%");
  TEST_CHECK(typed.front().control->typed && typed.front().control->value == 40.0);
  TEST_CHECK(provider.setControl(typed.front(), typed.front().control->value));
  TEST_CHECK(ran == std::vector<std::string>{"shell:volume-set 40%"});
  // Past the end is the end.
  TEST_CHECK(provider.query("volume 400").front().title == "Set Volume to 100%");
  volume->max = 150.0;
  TEST_CHECK(provider.query("vol 120").front().title == "Set Volume to 120%");

  // The name alone is a level to move: what was set a moment ago stands, and Escape puts back what was there.
  const LauncherResult level = *find(provider.query("volume"), "level:volume");
  TEST_CHECK(level.control->value == 40.0 && !level.control->typed);
  ran.clear();
  TEST_CHECK(provider.setControl(level, 45.0) && provider.setControl(level, 50.0));
  TEST_CHECK(provider.control(level)->text == "50%");
  provider.endControl(level, false);
  TEST_CHECK(ran.back() == "shell:volume-set 40%" && provider.control(level)->value == 40.0);
  provider.reset();
  TEST_CHECK(find(provider.query("volume"), "level:volume")->control->value == 65.0);

  // Nothing to set: no row.
  volume.reset();
  TEST_CHECK(find(provider.query("volume"), "level:volume") == nullptr);
  TEST_CHECK(find(provider.query("brightness 40"), "set:brightness") == nullptr);

  // Names come from Settings > Shortcuts. The volume keys act at once and the launcher stays; a screenshot waits until
  // the launcher has gone.
  ran.clear();
  const auto up = provider.query("volume up");
  TEST_CHECK(up.front().title == "Volume Up" && !provider.activate(up.front()));
  TEST_CHECK(ran == std::vector<std::string>{"shell:volume-up"});
  const auto shot = provider.query("screenshot window");
  TEST_CHECK(shot.front().id == "shell:screenshot-window" && provider.activate(shot.front()));
  TEST_CHECK(ran.size() == 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  refuse = true;
  TimerManager::instance().tick();
  for (const auto& call : DeferredCall::takePending()) {
    call();
  }
  TEST_CHECK(ran.back() == "shell:screenshot-window" && failed == std::vector<std::string>{"Screenshot of a Window"});
  TEST_CHECK(provider.query("record").front().id == "shell:screen-record-toggle");

  // The compositor's own actions: a row shows the shortcut in use, and one line summaries rank under every name.
  const auto commands = launcher::commands(
      {{.name = "window-snap", .param = "<side>", .summary = "Snap the floating window"},
       {.name = "window-toggle-fullscreen", .param = {}, .summary = "Toggle fullscreen or exit a window covering the focus"},
       {.name = "spawn", .param = "<cmd>", .summary = "Run a command"}},
      {{.chord = "Mod+Shift+s", .action = "spawn:noctalia msg screenshot-region"},
       {.chord = "Mod+Left", .action = "window-snap:left"}}
  );
  const auto snap = launcher::commandResults(commands, "snap left");
  TEST_CHECK(snap.size() == 1 && snap.front().id == "window-snap:left" && snap.front().subtitle == "Super Left");
  TEST_CHECK(launcher::commandResults(commands, "screenshot area").front().subtitle == "Super Shift s");
  const auto window = launcher::commandResults(commands, "window");
  TEST_CHECK(window.back().id == "window-toggle-fullscreen" && window.front().score > window.back().score);
  TEST_CHECK(find(launcher::commandResults(commands, ""), "spawn") == nullptr);
  TEST_CHECK(launcher::commandResults(commands, "eft").empty());
  return 0;
}
