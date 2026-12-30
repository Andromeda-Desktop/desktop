// Workspace dots: at most seven show, the current one keeps the middle, and a small end dot says more follow.

#include "shell/bar/widgets/island_dot_window.h"

#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cmath>

namespace {

  using namespace island_dot_window;
  constexpr float kDot = 7.0F;
  constexpr float kCapsule = 20.0F;
  constexpr float kGap = 5.0F;

  bool near(float a, float b) { return std::fabs(a - b) < 0.01F; }
  float total(int count) { return static_cast<float>(count - 1) * (kDot + kGap) + kCapsule; }
  // The middle of dot `i` while workspace `current` is the capsule.
  float middle(int i, int current) {
    const float start = static_cast<float>(i) * (kDot + kGap) + (i > current ? kCapsule - kDot : 0.0F);
    return start + (i == current ? kCapsule : kDot) * 0.5F;
  }
  Window at(int count, int current) { return window(total(count), middle(current, current), kDot, kCapsule, kGap); }
  float scale(int count, int current, int dot) {
    return dotScale(at(count, current), total(count), middle(dot, current), kDot, kGap);
  }

} // namespace

TEST_MAIN(island_dot_window) {
  // Up to seven: the strip as it is.
  for (int count = 1; count <= 7; ++count) {
    TEST_CHECK(near(at(count, 0).length, total(count)) && near(at(count, 0).offset, 0.0F));
    for (int i = 0; i < count; ++i) {
      TEST_CHECK(near(scale(count, 0, i), 1.0F));
    }
  }
  // Twelve: the island is as wide as with seven, wherever the current one is.
  for (int current = 0; current < 12; ++current) {
    TEST_CHECK(near(at(12, current).length, total(7)));
  }
  TEST_CHECK(near(at(12, 0).offset, 0.0F) && near(at(12, 3).offset, 0.0F));
  TEST_CHECK(near(at(12, 4).offset, kDot + kGap)); // one dot further: the strip slides by one
  TEST_CHECK(near(at(12, 11).offset, total(12) - total(7)));
  // The end that has more behind it carries the small dot, the other does not.
  TEST_CHECK(near(scale(12, 0, 0), 1.0F) && near(scale(12, 0, 6), kEndScale) && near(scale(12, 0, 5), 1.0F));
  TEST_CHECK(near(scale(12, 6, 3), kEndScale) && near(scale(12, 6, 9), kEndScale) && near(scale(12, 6, 6), 1.0F));
  TEST_CHECK(near(scale(12, 11, 11), 1.0F) && near(scale(12, 11, 5), kEndScale));

  // Beside the dock: one length for one workspace, two, four or twelve. The capsule fills what the dots leave.
  const auto beside = [](int count, int current) {
    const float capsule = fillingCapsule(count, kShownBesideDock, kDot, kCapsule, kGap);
    const float strip = static_cast<float>(count - 1) * (kDot + kGap) + capsule;
    const float centre = static_cast<float>(current) * (kDot + kGap) + capsule * 0.5F;
    return window(strip, centre, kDot, kCapsule, kGap, kShownBesideDock);
  };
  for (int count = 1; count <= 12; ++count) {
    for (int current = 0; current < count; ++current) {
      TEST_CHECK(near(beside(count, current).length, length(kShownBesideDock, kDot, kCapsule, kGap)));
      TEST_CHECK(count > kShownBesideDock || near(beside(count, current).offset, 0.0F));
      // No dot is cut in half at an end.
      const float dots = beside(count, current).offset / (kDot + kGap);
      TEST_CHECK(near(dots, std::round(dots)));
    }
  }
  TEST_CHECK(near(fillingCapsule(2, 4, kDot, kCapsule, kGap), 44.0F));
  TEST_CHECK(near(fillingCapsule(4, 4, kDot, kCapsule, kGap), kCapsule));
  TEST_CHECK(near(fillingCapsule(9, 4, kDot, kCapsule, kGap), kCapsule));
  return 0;
}
