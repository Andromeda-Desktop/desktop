#include "shell/shortcuts/shortcut_registry.h"
#include "shell/desktop/cards/quick_card_model.h"
#include "tests/test_main.h"

#include <cstdio>
#include <string>

namespace {

  bool check(bool ok, const std::string& what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
    return ok;
  }

  struct Button final : Shortcut {
    bool toggle = true;
    bool usable = true;
    bool lit = false;
    std::string why;

    std::string_view id() const override { return "button"; }
    std::string defaultLabel() const override { return "Wi-Fi"; }
    std::string_view iconOn() const override { return "on-icon"; }
    std::string_view iconOff() const override { return "off-icon"; }
    bool isToggle() const override { return toggle; }
    bool enabled() const override { return usable; }
    bool active() const override { return lit; }
    std::string unavailableReason() const override { return why; }
  };

} // namespace

TEST_MAIN(quick_card_model) {
  using desktop_cards::quickFace;
  bool ok = true;

  Button button;
  auto face = quickFace(button);
  ok &= check(face.available && !face.on && face.toggle, "off");
  ok &= check(face.glyph == "off-icon" && face.label == "Wi-Fi" && face.reason.empty(), "off shows the off symbol");

  button.lit = true;
  face = quickFace(button);
  ok &= check(face.available && face.on && face.glyph == "on-icon", "on");

  button.usable = false;
  face = quickFace(button);
  ok &= check(!face.available && !face.on, "not available is never on");

  button.usable = true;
  button.why = "no adapter";
  face = quickFace(button);
  ok &= check(!face.available && !face.on && face.reason == "no adapter", "a reason makes it not available");

  button.why.clear();
  button.toggle = false;
  face = quickFace(button);
  ok &= check(face.available && !face.on && !face.toggle, "an action has no on");

  using desktop_cards::quickScrollDirection;
  ok &= check(quickScrollDirection(-1.0F) == 1, "wheel up is more");
  ok &= check(quickScrollDirection(2.0F) == -1, "wheel down is less");
  ok &= check(quickScrollDirection(0.0F) == 0, "no step does nothing");

  return ok ? 0 : 1;
}
