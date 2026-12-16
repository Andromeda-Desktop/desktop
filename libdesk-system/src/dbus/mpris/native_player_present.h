#pragma once

#include <string_view>

// Private opt-in presentation method. An older player does not implement it:
// a card click must never retry with ordinary MPRIS Raise or a guessed window.
namespace native_player_present {
  inline constexpr char appId[] = "dev.andromeda.Player";
  inline constexpr char mprisName[] = "org.mpris.MediaPlayer2.andromeda.Player";
  inline constexpr char interface[] = "dev.andromeda.PlayerPresentation2";
  inline constexpr char method[] = "Present";

  [[nodiscard]] constexpr bool isNative(std::string_view name, std::string_view desktopEntry) noexcept {
    return name == mprisName || desktopEntry == appId;
  }
}
