#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace andromeda {

  // The modifier mask the focused window gets in place of Super for a Mac-style edit chord: Super+C/V/X/A/Z and
  // Super+Shift+Z become Ctrl+key; in a terminal only Super+C/V, as Ctrl+Shift+C/V. nullopt: not an edit chord.
  // `modifiers` is a wlr_keyboard_modifier mask without Caps Lock and Num Lock; `keysym` is the shortcut keysym.
  [[nodiscard]] std::optional<uint32_t> macEditChordModifiers(uint32_t keysym, uint32_t modifiers, bool terminal);

  // True for the app id of a terminal emulator that copies and pastes with Ctrl+Shift+C/V.
  [[nodiscard]] bool isTerminalAppId(std::string_view appId);

} // namespace andromeda
