#include "config/plain_start.h"

#include "check.h"
#include "config/config.h"

using andromeda::Config;
using andromeda::plainStartDue;

ANDROMEDA_TEST(twoCrashesInAMinuteAreDue) {
  CHECK(!plainStartDue("", 100.0));
  CHECK(!plainStartDue("95.10\n", 100.0));
  CHECK(plainStartDue("50.00\n95.10\n", 100.0));
  // The first is more than a minute old: the session has recovered in between.
  CHECK(!plainStartDue("30.00\n95.10\n", 100.0));
  // Damaged lines and times from another boot are no crashes.
  CHECK(!plainStartDue("crash\n4000.00\n95.10\n", 100.0));
}

ANDROMEDA_TEST(aPlainStartKeepsScreensInputAndShortcuts) {
  Config user;
  user.general.autostart = {"my-panel"};
  user.windowRules.emplace_back();
  user.layerRules.emplace_back();
  user.effects.presets.push_back({.name = "glow"});
  user.effects.window = "glow";
  user.animation.windowsIn.effect = "glow";
  user.outputs.emplace_back();
  user.keybinds.emplace_back();
  user.input.keyboard.layout = "us,np";
  user.layout.gap = 21;

  Config plain = user;
  andromeda::applyPlainStart(plain);
  CHECK(plain.general.autostart.empty());
  CHECK(plain.windowRules.empty() && plain.layerRules.empty());
  CHECK(plain.effects == andromeda::Effects{});
  CHECK(plain.animation.windowsIn.effect.empty() && !plain.animation.enabled);
  CHECK(plain.appearance.reduceTransparency);

  CHECK(plain.outputs == user.outputs);
  CHECK(plain.keybinds == user.keybinds);
  CHECK(plain.input == user.input);
  CHECK(plain.layout == user.layout);
}

int main() { return RUN_TESTS(); }
