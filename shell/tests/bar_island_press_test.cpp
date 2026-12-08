#include "shell/bar/bar_island_press.h"

#include <cassert>

int main() {
  const auto rest = islandPressContentOpacity(0.0F);
  const auto held = islandPressContentOpacity(1.0F);
  assert(rest == 1.0F);
  assert(held >= 0.85F && held < rest);
  // A fast press/release can carry spring velocity through a reversal. It must not flash brighter
  // than rest or darker than the intended pressed state.
  assert(islandPressContentOpacity(-0.2F) == rest);
  assert(islandPressContentOpacity(1.2F) == held);
  const auto halfway = islandPressContentOpacity(0.5F);
  assert(held < halfway && halfway < rest);
}
