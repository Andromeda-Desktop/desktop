#pragma once

#include "mpv_player.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A language as it names itself ("fre" -> "Français", "es-419" -> "Español" in "Latinoamérica"), or as named in
// `display` when that is not empty. Both empty when the tag names no language the system knows (und, mul, qaa).
struct LanguageName {
  std::string language;
  std::string region;
};
[[nodiscard]] LanguageName languageName(std::string_view tag, std::string_view display = {});

// How the Tracks menu names a track: its language, and the one note that tells it apart from its neighbours.
struct TrackName {
  enum class Note : std::uint8_t { None, Text, Forced, Sdh, Channels };
  std::string label; // empty: the caller shows "Track N"
  Note note = Note::None;
  std::string text; // Note::Text
  int channels = 0; // Note::Channels
  std::int64_t number = 0; // not 0: another row reads the same, so the caller also shows this track number
};
[[nodiscard]] TrackName nameTrack(const MpvPlayer::Track& track);
// One list of the menu, in row order.
[[nodiscard]] std::vector<TrackName> nameTracks(std::span<const MpvPlayer::Track> tracks);
