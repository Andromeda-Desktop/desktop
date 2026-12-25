#include "player_settings.h"

#include "app/settings_toml.h"

#include <algorithm>
#include <array>

namespace {

  using Style = MpvPlayer::SubtitleStyle;

  // In the order of the enum's values.
  constexpr std::array<std::string_view, 4> kFonts{"default", "sans", "serif", "mono"};
  constexpr std::array<std::string_view, 4> kEdges{"default", "plain", "outline", "background"};

  // state.json held the enum's number.
  template <typename E> E legacyChoice(const StateStore& state, std::string_view pointer, E last) {
    const int value = state.get<int>(pointer, 0);
    return value >= 0 && value <= static_cast<int>(last) ? static_cast<E>(value) : E{};
  }

} // namespace

std::variant<PlayerSettings, SettingsFileError> parsePlayerSettings(std::string_view text) {
  auto parsed = settings_toml::parse(text);
  if (auto* error = std::get_if<SettingsFileError>(&parsed)) {
    return std::move(*error);
  }
  PlayerSettings s;
  const settings_toml::Reader r(std::get<toml::table>(parsed));
  r.choice("subtitles", "font", kFonts, s.subtitles.font);
  r.integer("subtitles", "size", Style::kSmallest, Style::kLargest, s.subtitles.size);
  r.choice("subtitles", "edge", kEdges, s.subtitles.edge);
  r.integer("subtitles", "lift", Style::kLowest, Style::kHighest, s.subtitles.lift);
  return s;
}

std::string writePlayerSettings(const PlayerSettings& s, std::string_view previous) {
  toml::table root = settings_toml::tablesOf(previous);
  auto& subtitles = settings_toml::tableIn(root, "subtitles");
  subtitles.insert_or_assign("font", kFonts[static_cast<std::size_t>(s.subtitles.font)]);
  subtitles.insert_or_assign("size", s.subtitles.size);
  subtitles.insert_or_assign("edge", kEdges[static_cast<std::size_t>(s.subtitles.edge)]);
  subtitles.insert_or_assign("lift", s.subtitles.lift);
  return settings_toml::document(
      "Andromeda Player preferences. The subtitle Appearance page edits this file; hand edits apply at once.", root);
}

void adoptPlayerState(PlayerSettingsFile& file, StateStore& state) {
  std::optional<PlayerSettings> old;
  if (state.data().contains(nlohmann::json::json_pointer("/player/subtitles"))) {
    old.emplace();
    Style& style = old->subtitles;
    style.font = legacyChoice(state, "/player/subtitles/font", Style::Font::Mono);
    // Clamped as the player applied them.
    style.size = std::clamp(state.get<int>("/player/subtitles/size", style.size), Style::kSmallest, Style::kLargest);
    style.edge = legacyChoice(state, "/player/subtitles/edge", Style::Edge::Background);
    style.lift = std::clamp(state.get<int>("/player/subtitles/lift", style.lift), Style::kLowest, Style::kHighest);
  }
  file.adopt(state, {"/player/subtitles"}, old);
}
