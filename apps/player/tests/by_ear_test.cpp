#include "by_ear.h"

#include <cmath>
#include <cstdio>

namespace {
  int failures = 0;
  void check(bool ok, const char* what) {
    if (!ok) {
      ++failures;
      std::fprintf(stderr, "FAIL: %s\n", what);
    }
  }
  bool near(std::optional<double> value, double wanted) { return value.has_value() && std::abs(*value - wanted) < 1e-9; }
} // namespace

int main() {
  using enum ByEar::Press;
  ByEar ear;
  check(!ear.waitsAfter().has_value(), "waits before a press");
  check(!ear.press(Heard, 10.0).has_value(), "one press moved the subtitles");
  check(ear.waitsAfter() == Heard, "does not wait for the line to be seen");
  check(near(ear.press(Seen, 12.5), -2.5), "a line seen 2.5 s after it was heard has to come 2.5 s earlier");
  check(!ear.waitsAfter().has_value(), "still waits after both");

  check(!ear.press(Seen, 40.0).has_value(), "the other order: one press moved the subtitles");
  check(near(ear.press(Heard, 41.25), 1.25), "a line heard 1.25 s after it was seen has to come 1.25 s later");

  // The wrong line: the same press again starts over.
  (void)ear.press(Heard, 50.0);
  check(!ear.press(Heard, 60.0).has_value(), "the same press twice moved the subtitles");
  check(near(ear.press(Seen, 59.0), 1.0), "the older of two equal presses was used, or going back in the film counts wrong");

  (void)ear.press(Seen, 70.0);
  ear.forget();
  check(!ear.press(Heard, 71.0).has_value(), "a forgotten press was used");
  return failures == 0 ? 0 : 1;
}
