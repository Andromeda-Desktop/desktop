#include "check.h"
#include "protocols/action_trail.h"

#include <chrono>
#include <string>

using namespace andromeda::trail;
using namespace std::chrono_literals;

int main() {
  // A command keeps what names it and loses what it was given.
  CHECK(commandName("launcher-toggle") == "launcher-toggle");
  CHECK(commandName("panel-open launcher") == "panel-open launcher");
  CHECK(commandName("panel-open launcher tax return 2026") == "panel-open launcher …");
  CHECK(commandName("volume-up 5") == "volume-up 5");
  CHECK(commandName("  brightness-set   +10% ") == "brightness-set +10%");
  CHECK(commandName("notify Meeting with Asha") == "notify …");
  CHECK(commandName("brightness-set 100%") == "brightness-set 100%");
  // A phone number, a code.
  CHECK(commandName("dial +9779812345678") == "dial …");
  CHECK(commandName("unlock 4711") == "unlock …");
  CHECK(commandName("") == "");

  CHECK(programName("/usr/bin/foot -e vim diary.txt") == "foot");
  CHECK(programName("TOKEN=secret GDK_SCALE=2 firefox --private-window") == "firefox");
  CHECK(programName("TOKEN=secret") == "");
  CHECK(programName("NOTE=\"tax return\" TOKEN='a b' foot") == "foot");
  CHECK(programName("NOTE=tax\\ return foot") == "foot");
  CHECK(programName("\"/usr/bin/foot\" diary.txt") == "foot");
  CHECK(programName("\"/home/asha/tax return.sh\" 2026") == "a script");
  CHECK(programName("~/bin/divorce.sh") == "a script");
  CHECK(programName("NOTE=\"tax return") == "");
  CHECK(programName("") == "");

  Repeats repeats;
  const Repeats::Clock::time_point start{};
  CHECK(repeats.pass("volume-up", kHeldKey, start));
  CHECK(!repeats.pass("volume-up", kHeldKey, start + 30ms));
  CHECK(repeats.pass("volume-down", kHeldKey, start + 40ms));
  CHECK(!repeats.pass("volume-up", kHeldKey, start + 299ms));
  CHECK(repeats.pass("volume-up", kHeldKey, start + 300ms));
  // Many other lines push the oldest out, never the memory up.
  for (int i = 0; i < 100; ++i) {
    CHECK(repeats.pass(std::to_string(i), 1h, start + 1s + i * 1ms));
  }
  CHECK(repeats.pass("volume-up", 1h, start + 2s));
  return 0;
}
