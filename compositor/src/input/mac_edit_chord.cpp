#include "input/mac_edit_chord.h"

#include <wlr/types/wlr_keyboard.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <array>
#include <cctype>

namespace andromeda {

  std::optional<uint32_t> macEditChordModifiers(uint32_t keysym, uint32_t modifiers, bool terminal) {
    const xkb_keysym_t key = xkb_keysym_to_lower(keysym);
    constexpr uint32_t kSuper = WLR_MODIFIER_LOGO;
    constexpr uint32_t kSuperShift = WLR_MODIFIER_LOGO | WLR_MODIFIER_SHIFT;
    if (terminal) {
      if (modifiers == kSuper && (key == XKB_KEY_c || key == XKB_KEY_v)) {
        return WLR_MODIFIER_CTRL | WLR_MODIFIER_SHIFT;
      }
      return std::nullopt;
    }
    switch (key) {
      case XKB_KEY_c:
      case XKB_KEY_v:
      case XKB_KEY_x:
      case XKB_KEY_a:
        if (modifiers == kSuper) {
          return WLR_MODIFIER_CTRL;
        }
        return std::nullopt;
      case XKB_KEY_z:
        if (modifiers == kSuper) {
          return WLR_MODIFIER_CTRL;
        }
        if (modifiers == kSuperShift) {
          return WLR_MODIFIER_CTRL | WLR_MODIFIER_SHIFT;
        }
        return std::nullopt;
      default:
        return std::nullopt;
    }
  }

  bool isTerminalAppId(std::string_view appId) {
    static constexpr std::array<std::string_view, 15> kTerminals{
        "dev.andromeda.terminal",
        "foot",
        "footclient",
        "kitty",
        "alacritty",
        "com.mitchellh.ghostty",
        "org.wezfurlong.wezterm",
        "org.gnome.console",
        "org.gnome.terminal",
        "gnome-terminal-server",
        "org.gnome.ptyxis",
        "org.kde.konsole",
        "konsole",
        "xfce4-terminal",
        "tilix",
    };
    return std::ranges::any_of(kTerminals, [appId](std::string_view known) {
      return std::ranges::equal(appId, known, [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == b;
      });
    });
  }

} // namespace andromeda
