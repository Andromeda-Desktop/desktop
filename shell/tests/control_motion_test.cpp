// A switch made anew while it travels goes on from where the old one stood, and one with another key does not move.
#include "render/scene/input_area.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/control_motion.h"

#include <chrono>
#include <memory>

namespace {

  Toggle* addToggle(Node& page, const char* key, bool checked) {
    auto toggle = std::make_unique<Toggle>();
    toggle->setCheckedImmediate(checked);
    toggle->setTabFocusKey(key);
    return static_cast<Toggle*>(page.addChild(std::move(toggle)));
  }

} // namespace

TEST_MAIN(control_motion) {
  AnimationManager animations;
  Node page;
  page.setAnimationManager(&animations);
  auto clock = std::chrono::steady_clock::now();
  const auto run = [&](int ms) {
    for (int at = 0; at < ms; at += 8) {
      clock += std::chrono::milliseconds(8);
      animations.tickAt(clock);
    }
  };

  Toggle* before = addToggle(page, "dock.enabled", false);
  before->setChecked(true);
  run(48);
  const float reached = before->motion().knob;
  TEST_CHECK(reached > 0.05F && reached < 0.95F);
  TEST_CHECK(before->motion().knobVelocity > 0.0F);

  ControlMotion motion;
  motion.capture(page);
  page.removeChild(before);
  Toggle* after = addToggle(page, "dock.enabled", true);
  Toggle* other = addToggle(page, "dock.magnification", true);
  TEST_CHECK(after->motion().knob == 1.0F);
  motion.resume(page);
  TEST_CHECK(after->motion().knob == reached);
  TEST_CHECK(other->motion().knob == 1.0F);
  run(8);
  TEST_CHECK(after->motion().knob > reached);
  run(3000);
  TEST_CHECK(after->motion().knob == 1.0F && after->motion().color == 1.0F);

  const auto addCheckbox = [&](bool checked) {
    auto box = std::make_unique<Checkbox>();
    box->setChecked(checked);
    box->focusArea()->setTabFocusKey("bar.monitors=eDP-1");
    return static_cast<Checkbox*>(page.addChild(std::move(box)));
  };
  Checkbox* unchecked = addCheckbox(false);
  unchecked->setChecked(true);
  run(48);
  const float mark = unchecked->motion().shown;
  TEST_CHECK(mark > 0.05F && mark < 0.95F);
  motion.capture(page);
  page.removeChild(unchecked);
  Checkbox* checked = addCheckbox(true);
  TEST_CHECK(checked->motion().shown == 1.0F);
  motion.resume(page);
  TEST_CHECK(checked->motion().shown == mark);
  run(3000);
  TEST_CHECK(checked->motion().shown == 1.0F);
  return 0;
}
