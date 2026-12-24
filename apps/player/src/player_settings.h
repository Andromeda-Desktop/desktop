#pragma once

#include "app/settings_file.h"
#include "mpv_player.h"

#include <string>
#include <string_view>
#include <variant>

// The user's choices, from $XDG_CONFIG_HOME/andromeda/player.toml.
struct PlayerSettings {
  MpvPlayer::SubtitleStyle subtitles; // [subtitles]
  bool operator==(const PlayerSettings&) const = default;
};

using PlayerSettingsFile = SettingsFile<PlayerSettings>;

// A syntax error rejects the file; a bad value only loses its own key.
[[nodiscard]] std::variant<PlayerSettings, SettingsFileError> parsePlayerSettings(std::string_view text);
[[nodiscard]] std::string writePlayerSettings(const PlayerSettings& settings, std::string_view previous);
// Moves the subtitle style that state.json held into the file.
void adoptPlayerState(PlayerSettingsFile& file, StateStore& state);
