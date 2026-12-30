// Which outputs a plugin draws the wallpaper of, and that they come back when the plugin goes.
#include "shell/wallpaper/external_outputs.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

TEST_MAIN(wallpaper_external_outputs) {
  wallpaper::ExternalOutputs outputs;
  TEST_CHECK(outputs.claim(1, "DP-1") && !outputs.claim(1, "DP-1") && outputs.claim(1, "eDP-1"));
  TEST_CHECK(outputs.contains("DP-1") && !outputs.contains("DP-2"));

  // A plugin that goes gives back all it had, and nothing of another plugin.
  TEST_CHECK(outputs.claim(2, "DP-2"));
  TEST_CHECK(outputs.release(1));
  TEST_CHECK(!outputs.contains("DP-1") && !outputs.contains("eDP-1") && outputs.contains("DP-2"));
  TEST_CHECK(!outputs.release(1) && !outputs.release(3));

  // Two on one output: it comes back when the last of them goes.
  TEST_CHECK(!outputs.claim(3, "DP-2"));
  TEST_CHECK(!outputs.release(2) && outputs.contains("DP-2"));
  TEST_CHECK(outputs.release(3) && !outputs.contains("DP-2"));

  // Asked for by name it comes back whoever had it: a plugin's panel may end what its service began.
  TEST_CHECK(outputs.claim(4, "DP-1") && outputs.giveBack("DP-1") && !outputs.contains("DP-1"));
  TEST_CHECK(!outputs.giveBack("DP-1") && !outputs.release(4));
  return 0;
}
