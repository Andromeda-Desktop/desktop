#include "mpv_player.h"

#include <algorithm>
#include <chrono>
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
  player.selectTrack(Kind::Subtitle, 1);
  player.selectTrack(Kind::Audio, 2);
  if (!wait("audio 2 without losing subtitle 1", [&] { return active(Kind::Audio) == 2 && active(Kind::Subtitle) == 1; })) {
    return 1;
  }
  player.selectTrack(Kind::Subtitle, 0);
  if (!wait("Off does not mute audio", [&] { return active(Kind::Subtitle) == 0 && active(Kind::Audio) == 2; })) {
    return 1;
  }
  player.addSubtitle(argv[2]);
  if (!wait("select external subtitle", [&] {
        return std::ranges::any_of(state.tracks, [](const auto& t) {
          return t.kind == Kind::Subtitle && t.selected && t.external && t.title == "custom.srt";
        });
      })) {
    return 1;
  }
  player.cycleSubtitles();
  return wait("cycle off the last subtitle", [&] { return active(Kind::Subtitle) == 0; }) ? 0 : 1;
}
