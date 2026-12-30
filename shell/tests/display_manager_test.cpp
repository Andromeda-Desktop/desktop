// Which login screens Settings may offer: one that Debian's unit file keeps from starting would leave the computer
// without any.
#include "system/display_manager.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>

TEST_MAIN(display_manager) {
  using display_manager::nameOf;
  using display_manager::wouldStart;

  constexpr auto kSddm =
      R"unit(ExecStartPre=/bin/sh -c '[ "$(cat /etc/X11/default-display-manager)" = "/usr/bin/sddm" ]')unit";
  TEST_CHECK(wouldStart("sddm.service", "ExecStart=/usr/bin/sddm", ""));
  TEST_CHECK(wouldStart("sddm.service", kSddm, "/usr/bin/sddm\n"));
  TEST_CHECK(!wouldStart("sddm.service", kSddm, "/usr/sbin/gdm3\n"));
  TEST_CHECK(!wouldStart("sddm.service", kSddm, ""));

  TEST_CHECK(nameOf(display_manager::kAndromedaUnit) == "Andromeda");
  TEST_CHECK(nameOf("gdm.service") == "GDM");
  TEST_CHECK(nameOf("plasmalogin.service") == "Plasma Login Manager");
  TEST_CHECK(nameOf("tuigreet.service") == "tuigreet");
  return EXIT_SUCCESS;
}
