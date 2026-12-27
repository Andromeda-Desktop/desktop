#include "mpv_player.h"
#include "mpv_lib.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <poll.h>
#include <print>

int main(int argc, char** argv) {
  if (argc != 3) {
    return 1;
  }
  MpvPlayer player;
  if (!player.initialize()) {
    return 77;
  }
  using Kind = MpvPlayer::TrackKind;
  const auto& state = player.state();
  std::vector<pollfd> fds;
  player.addPollFds(fds);
  const auto wait = [&](const char* what, auto ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    do {
      if (poll(fds.data(), fds.size(), 100) > 0) {
        player.dispatch(fds, 0);
      }
      if (ready()) {
        return true;
      }
    } while (std::chrono::steady_clock::now() < deadline);
    std::println(stderr, "track_selection: {}", what);
    return false;
  };
  const auto active = [&](Kind kind) {
    const auto it = std::ranges::find_if(state.tracks, [=](const auto& t) { return t.kind == kind && t.selected; });
    return it == state.tracks.end() ? 0 : it->id;
  };
  player.load(argv[1], 0.0);
  if (!wait("two audio tracks and one embedded subtitle", [&] { return !state.idle && state.tracks.size() == 3; })) {
    return 1;
  }
  player.setPaused(true);
  if (!wait("chapter titles", [&] {
        return state.paused && state.canSeek() && state.chapters.size() == 2 && state.chapters[1].title == "Second";
      })) {
    return 1;
  }
  player.seekTo(state.chapters[1].start);
  if (!wait("seek to second chapter", [&] { return !player.seekPending() && state.position >= 3.9 && state.position <= 4.1; })) {
    return 1;
  }
  const auto red = MpvPlayer::preview(argv[1], 1, 160, 90);
  const auto blue = MpvPlayer::preview(argv[1], 6, 160, 90);
  constexpr std::size_t center = (45 * 160 + 80) * 4;
  double playbackTime = -1.0;
  if (red.size() != 160 * 90 * 4 || blue.size() != red.size() || red[center] < 200 || red[center + 2] > 50
      || blue[center] > 50 || blue[center + 2] < 200
      || player.lib()->getProperty(player.handle(), "time-pos", MPV_FORMAT_DOUBLE, &playbackTime) < 0
      || playbackTime < 3.9 || playbackTime > 4.1) {
    std::println(stderr, "track_selection: hovering over different chapters must not move playback");
    return 1;
  }
  player.setSpeed(1.5);
  player.setRepeat(MpvPlayer::Repeat::One);
  if (!wait("rate and repeat", [&] { return state.speed == 1.5 && state.repeat == MpvPlayer::Repeat::One; })) {
    return 1;
  }
  player.setRepeat(MpvPlayer::Repeat::Off);
  player.setSpeed(1.0);
  if (!wait("normal playback", [&] { return state.speed == 1.0 && state.repeat == MpvPlayer::Repeat::Off; })) {
    return 1;
  }
  player.selectTrack(Kind::Subtitle, 1);
  player.selectTrack(Kind::Audio, 2);
  if (!wait("audio 2 without losing subtitle 1", [&] { return active(Kind::Audio) == 2 && active(Kind::Subtitle) == 1; })) {
    return 1;
  }
  const auto caption = [&] {
    double position = -1.0;
    player.lib()->getProperty(player.handle(), "sub-pos", MPV_FORMAT_DOUBLE, &position);
    return position;
  };
  player.setSubtitleCeiling(80);
  // mpv keeps its margin (in 1/720 of the height) under the text, so the line sits that much lower.
  double margin = 0.0;
  player.lib()->getProperty(player.handle(), "sub-margin-y", MPV_FORMAT_DOUBLE, &margin);
  const auto clearsControls = [&] { return std::abs(caption() - (80.0 + margin * 100.0 / 720.0)) < 0.01; };
  if (!wait("captions above controls", clearsControls)) {
    return 1;
  }
  player.setSubtitleCeiling();
  if (!wait("restore configured subtitle position", [&] { return caption() == 92.0; })) {
    return 1;
  }
  const auto property = [&](const char* name) {
    char* raw = nullptr;
    if (player.lib()->getProperty(player.handle(), name, MPV_FORMAT_STRING, &raw) < 0 || raw == nullptr) {
      return std::string{};
    }
    std::string result(raw);
    player.lib()->free(raw);
    return result;
  };
  const auto initialFont = property("sub-font");
  const auto initialSize = property("sub-font-size");
  const auto* outline = property("sub-outline-size").empty() ? "sub-border-size" : "sub-outline-size";
  const auto initialOutline = property(outline);
  const auto initialBackground = property("sub-back-color");
  const auto initialBorder = property("sub-border-style");
  using Style = MpvPlayer::SubtitleStyle;
  Style style{.font = Style::Font::Mono, .size = 120, .edge = Style::Edge::Outline, .lift = 20};
  if (!player.setSubtitleStyle(style) || !wait("style changes without restarting playback", [&] {
        return caption() == 72.0 && property("sub-font") == "monospace" && property("sub-font-size") != initialSize
            && property(outline) != initialOutline && active(Kind::Audio) == 2 && state.paused;
      })) {
    return 1;
  }
  player.setSubtitleCeiling(80);
  style.edge = Style::Edge::Background;
  if (!player.setSubtitleStyle(style) || !wait("lift survives controls; box replaces outline", [&] {
        return caption() == 72.0 && property("sub-back-color") != initialBackground
            && (initialBorder.empty() || property("sub-border-style") == "background-box");
      })) {
    return 1;
  }
  if (!player.setSubtitleStyle({}) || !wait("reset keeps controls clear and restores mpv settings", [&] {
        return clearsControls() && property("sub-font") == initialFont && property("sub-font-size") == initialSize
            && property(outline) == initialOutline && property("sub-back-color") == initialBackground
            && property("sub-border-style") == initialBorder;
      })) {
    return 1;
  }
  player.selectTrack(Kind::Subtitle, 0);
  if (!wait("Off does not mute audio", [&] { return active(Kind::Subtitle) == 0 && active(Kind::Audio) == 2 && caption() == 92.0; })) {
    return 1;
  }
  player.addSubtitle(argv[2]);
  if (!wait("select external subtitle", [&] {
        return clearsControls() && std::ranges::any_of(state.tracks, [](const auto& t) {
          return t.kind == Kind::Subtitle && t.selected && t.external && t.title == "custom.srt";
        });
      })) {
    return 1;
  }
  player.cycleSubtitles();
  return wait("cycle off the last subtitle", [&] { return active(Kind::Subtitle) == 0; }) ? 0 : 1;
}
