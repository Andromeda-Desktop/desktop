#pragma once

#include "design_tokens.h"
#include "render/core/color.h"

// The colours of the lock screen, its editor and the greeter: the dark scheme over a wallpaper (rulebook 9.15), whatever
// the desktop's scheme. Read them at use: a debug build edits tokens live.
namespace lock_ink {

  [[nodiscard]] inline Color ink1() { return rgbaHex(Tokens::componentLockInk1); }
  [[nodiscard]] inline Color ink2() { return rgbaHex(Tokens::componentLockInk2); }
  [[nodiscard]] inline Color ink3() { return rgbaHex(Tokens::componentLockInk3); }
  // Text on the wallpaper beside a dark glass clock.
  [[nodiscard]] inline Color darkInk1() { return rgbaHex(Tokens::schemeLight.label1); }
  [[nodiscard]] inline Color darkInk2() { return rgbaHex(Tokens::schemeLight.label2); }
  [[nodiscard]] inline Color glass() { return rgbaHex(Tokens::componentLockGlass); }
  [[nodiscard]] inline Color glassThick() { return rgbaHex(Tokens::componentLockGlassThick); }
  [[nodiscard]] inline Color glassEditor() { return rgbaHex(Tokens::componentLockGlassEditor); }
  [[nodiscard]] inline Color edge() { return rgbaHex(Tokens::componentLockEdge); }
  [[nodiscard]] inline Color well() { return rgbaHex(Tokens::componentLockWell); }
  [[nodiscard]] inline Color rowOn() { return rgbaHex(Tokens::componentLockRowOn); }
  [[nodiscard]] inline Color picked() { return rgbaHex(Tokens::componentLockPicked); }
  [[nodiscard]] inline Color pickedInk() { return rgbaHex(Tokens::componentLockPickedInk); }
  [[nodiscard]] inline Color slotEdge() { return rgbaHex(Tokens::componentLockSlotEdge); }
  [[nodiscard]] inline Color zoneEdge() { return rgbaHex(Tokens::componentLockZoneEdge); }
  [[nodiscard]] inline Color textShadow() { return rgbaHex(Tokens::componentLockTextShadow); }
  [[nodiscard]] inline Color avatarFrom() { return rgbaHex(Tokens::componentLockAvatarFrom); }
  [[nodiscard]] inline Color avatarTo() { return rgbaHex(Tokens::componentLockAvatarTo); }

  [[nodiscard]] inline Color fill1() { return rgbaHex(Tokens::schemeDark.fill1); }
  [[nodiscard]] inline Color fill2() { return rgbaHex(Tokens::schemeDark.fill2); }
  [[nodiscard]] inline Color fill3() { return rgbaHex(Tokens::schemeDark.fill3); }
  [[nodiscard]] inline Color accent() { return rgbaHex(Tokens::schemeDark.accent); }
  [[nodiscard]] inline Color accentText() { return rgbaHex(Tokens::schemeDark.accentText); }
  [[nodiscard]] inline Color onAccent() { return rgbaHex(Tokens::schemeDark.onAccent); }
  [[nodiscard]] inline Color danger() { return rgbaHex(Tokens::schemeDark.danger); }
  [[nodiscard]] inline Color dangerText() { return rgbaHex(Tokens::schemeDark.dangerText); }
  [[nodiscard]] inline Color success() { return rgbaHex(Tokens::schemeDark.success); }
  [[nodiscard]] inline Color popover() { return rgbaHex(Tokens::schemeDark.popover); }
  [[nodiscard]] inline Color scrim() { return rgbaHex(Tokens::schemeDark.scrim); }

} // namespace lock_ink
