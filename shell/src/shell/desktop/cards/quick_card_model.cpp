#include "shell/desktop/cards/quick_card_model.h"

#include "shell/control_center/shortcut_registry.h"

namespace desktop_cards {

  QuickFace quickFace(const Shortcut& shortcut) {
    QuickFace face{
        .toggle = shortcut.isToggle(),
        .glyph = shortcut.displayIcon(),
        .label = shortcut.defaultLabel(),
        .reason = shortcut.unavailableReason(),
    };
    face.available = face.reason.empty() && shortcut.enabled();
    face.on = face.available && face.toggle && shortcut.active();
    return face;
  }

  int quickScrollDirection(float steps) {
    if (steps == 0.0F) {
      return 0;
    }
    return steps < 0.0F ? 1 : -1;
  }

} // namespace desktop_cards
