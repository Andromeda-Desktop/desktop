#include "input/mac_edit_chord.h"

#include "check.h"

#include <wlr/types/wlr_keyboard.h>
#include <xkbcommon/xkbcommon.h>

using andromeda::isTerminalAppId;
using andromeda::macEditChordModifiers;

namespace {
  constexpr uint32_t kSuper = WLR_MODIFIER_LOGO;
  constexpr uint32_t kShift = WLR_MODIFIER_SHIFT;
  constexpr uint32_t kCtrl = WLR_MODIFIER_CTRL;
} // namespace

ANDROMEDA_TEST(superEditKeysBecomeCtrlInAWindow) {
  for (const uint32_t sym : {XKB_KEY_c, XKB_KEY_v, XKB_KEY_x, XKB_KEY_a, XKB_KEY_z}) {
    CHECK_EQ(macEditChordModifiers(sym, kSuper, false).value_or(0), kCtrl);
  }
  CHECK_EQ(macEditChordModifiers(XKB_KEY_Z, kSuper | kShift, false).value_or(0), kCtrl | kShift);
}

ANDROMEDA_TEST(otherChordsPass) {
  CHECK(!macEditChordModifiers(XKB_KEY_q, kSuper, false).has_value());
  CHECK(!macEditChordModifiers(XKB_KEY_c, kSuper | kShift, false).has_value());
  CHECK(!macEditChordModifiers(XKB_KEY_c, kSuper | kCtrl, false).has_value());
  CHECK(!macEditChordModifiers(XKB_KEY_c, kCtrl, false).has_value());
  CHECK(!macEditChordModifiers(XKB_KEY_c, 0, false).has_value());
}

ANDROMEDA_TEST(terminalGetsOnlyCopyAndPasteWithShift) {
  CHECK_EQ(macEditChordModifiers(XKB_KEY_c, kSuper, true).value_or(0), kCtrl | kShift);
  CHECK_EQ(macEditChordModifiers(XKB_KEY_v, kSuper, true).value_or(0), kCtrl | kShift);
  CHECK(!macEditChordModifiers(XKB_KEY_z, kSuper, true).has_value());
  CHECK(!macEditChordModifiers(XKB_KEY_a, kSuper, true).has_value());
}

ANDROMEDA_TEST(terminalAppIdsMatchWithoutCase) {
  CHECK(isTerminalAppId("Alacritty"));
  CHECK(isTerminalAppId("dev.andromeda.Terminal"));
  CHECK(!isTerminalAppId("firefox"));
  CHECK(!isTerminalAppId("foot-extra"));
  CHECK(!isTerminalAppId(""));
}

int main() { return RUN_TESTS(); }
