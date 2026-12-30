#include "system/dimmed_levels.h"

#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cmath>
#include <optional>
#include <string>

namespace {

  bool gives(std::optional<float> level, float expected) {
    return level.has_value() && std::abs(*level - expected) < 0.001F;
  }

  // What the next shell reads.
  DimmedLevels restarted(const DimmedLevels& levels) {
    DimmedLevels next;
    next.read(levels.text());
    return next;
  }

} // namespace

TEST_MAIN(dimmed_levels) {
  // The idle dim (to half) over the low-power step: one level to go back to, the user's own.
  DimmedLevels levels;
  levels.add("eDP-1", {.from = 0.7F, .to = 0.35F});
  levels.add("eDP-1", {.from = 0.8F, .to = DimmedLevels::lowPower(0.8F, 0.0F)});
  levels.add("DP-1", {.from = 1.0F, .to = 0.5F});

  DimmedLevels next = restarted(levels);
  TEST_CHECK(gives(next.take("eDP-1", 0.35F), 0.8F));
  // Once: a second restart at the user's level does not raise or lower it again.
  TEST_CHECK(!next.take("eDP-1", 0.35F).has_value());
  // DP-1 is not plugged in: it stays owed, over another restart too, until it is back.
  TEST_CHECK(!next.empty());
  next = restarted(next);
  TEST_CHECK(gives(next.take("DP-1", 0.5F), 1.0F));
  TEST_CHECK(next.empty() && next.text().empty());

  // The step ended before the idle dim while the display was away.
  next = {};
  next.add("eDP-1", {.from = 0.8F, .to = 0.7F});
  next.add("eDP-1", {.from = 0.7F, .to = 0.35F});
  TEST_CHECK(gives(next.take("eDP-1", 0.35F), 0.8F));

  // Brightness changed by hand after the crash stays.
  next = restarted(levels);
  TEST_CHECK(!next.take("eDP-1", 0.6F).has_value());
  TEST_CHECK(!next.take("eDP-1", 0.35F).has_value());

  // Changed by hand while the step held, then dimmed: back to the level the user chose, not to the one before the step.
  levels = {};
  levels.add("eDP-1", {.from = 0.5F, .to = 0.25F});
  levels.add("eDP-1", {.from = 0.8F, .to = 0.7F});
  TEST_CHECK(gives(restarted(levels).take("eDP-1", 0.25F), 0.5F));

  // A display that was never dimmed is owed nothing, and a damaged file gives nothing.
  TEST_CHECK(!levels.take("HDMI-A-1", 0.5F).has_value());
  next = {};
  next.read("8000 3500\n-1 2 eDP-1\n8000 20000 eDP-1\nx y eDP-1\n\n8000 3500 ");
  TEST_CHECK(next.empty());

  TEST_CHECK(std::abs(DimmedLevels::lowPower(0.15F, 0.0F) - 0.1F) < 0.001F);
  TEST_CHECK(std::abs(DimmedLevels::lowPower(0.35F, 0.3F) - 0.3F) < 0.001F);
  return 0;
}
