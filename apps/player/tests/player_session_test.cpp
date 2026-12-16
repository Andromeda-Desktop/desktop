#include "player_session.h"

#include "core/poll_loop.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <optional>
#include <poll.h>
#include <print>

namespace {
  using namespace std::chrono_literals;
  using Kind = MpvPlayer::TrackKind;

  std::int64_t subtitle(const MpvPlayer& player) {
    const auto& tracks = player.state().tracks;
    const auto it = std::ranges::find_if(tracks, [](const MpvPlayer::Track& track) {
      return track.kind == Kind::Subtitle && track.selected;
    });
    return it == tracks.end() ? 0 : it->id;
  }
}

int main(int argc, char** argv) {
  if (argc != 3) {
    return 1;
  }

  PollLoop loop(PollLoop::Kind::Worker);
  int firstEvents = 0;
  int secondEvents = 0;
  std::optional<PlayerSession> first(std::in_place);
  PlayerSession second;
  auto& a = first->engine();
  auto& b = second.engine();
  if (!a.initialize() || !b.initialize()) {
    return 77;
  }
  const auto onFirst = [&](bool) { ++firstEvents; };
  first->attach(loop, onFirst);
  second.attach(loop, [&](bool) { ++secondEvents; });

  const auto wait = [&](const char* what, auto ready) {
    const auto deadline = std::chrono::steady_clock::now() + 4s;
    do {
      std::vector<pollfd> fds;
      loop.prepare(fds);
      if (poll(fds.data(), fds.size(), 50) < 0) {
        if (errno == EINTR) {
          continue;
        }
        break;
      }
      loop.dispatch(fds);
      if (ready()) {
        return true;
      }
    } while (std::chrono::steady_clock::now() < deadline);
    std::println(stderr, "player_session: {}", what);
    return false;
  };
  const auto sources = [&] {
    std::vector<pollfd> fds;
    loop.prepare(fds);
    return fds.size();
  };

  if (sources() != 2 || !a.load(argv[1], 0.0) || !b.load(argv[1], 0.0) || !a.append(argv[1])
      || !wait("callbacks, seekability and independent queue counts", [&] {
           return firstEvents > 0 && secondEvents > 0 && a.state().canSeek() && b.state().canSeek()
                 && a.state().queueCount == 2 && b.state().queueCount == 1;
         })) {
    return 1;
  }

  a.setPaused(true);
  b.setPaused(true);
  if (!wait("both engines pause", [&] { return a.state().paused && b.state().paused; })) {
    return 1;
  }
  if (!wait("second engine has an embedded subtitle", [&] {
        return std::ranges::any_of(b.state().tracks, [](const MpvPlayer::Track& track) {
          return track.kind == Kind::Subtitle && !track.external;
        });
      })) {
    return 1;
  }
  const auto embedded = std::ranges::find_if(b.state().tracks, [](const MpvPlayer::Track& track) {
    return track.kind == Kind::Subtitle && !track.external;
  })->id;
  b.selectTrack(Kind::Subtitle, embedded);
  if (!wait("second engine selects its embedded subtitle", [&] { return subtitle(b) == embedded; })) {
    return 1;
  }
  const double positionB = b.state().position;
  a.seekTo(4.0);
  a.addSubtitle(argv[2]);
  if (!wait("seek and external subtitle stay with the first engine", [&] {
        return !a.seekPending() && std::abs(a.state().position - 4.0) < 0.3
               && std::ranges::any_of(a.state().tracks, [](const MpvPlayer::Track& track) {
                    return track.kind == Kind::Subtitle && track.external && track.selected;
                  })
               && subtitle(b) == embedded;
      }) || std::abs(b.state().position - positionB) >= 0.3
         || std::ranges::any_of(b.state().tracks, [](const MpvPlayer::Track& track) { return track.external; })) {
    return 1;
  }

  const auto external = subtitle(a);
  b.selectTrack(Kind::Subtitle, 0);
  if (!wait("second engine can switch off its own subtitle", [&] { return subtitle(b) == 0; })
      || external == 0 || subtitle(a) != external) {
    return 1;
  }

  // Explicit detach stops event delivery, but does not tear down the other
  // engine (or its poll registration). Destruction also detaches automatically.
  const int stoppedAt = firstEvents;
  first->detach();
  a.setPaused(false);
  b.seekTo(2.0);
  if (sources() != 1 || !wait("remaining engine receives events after detach", [&] {
        return !b.seekPending() && std::abs(b.state().position - 2.0) < 0.3;
      }) || firstEvents != stoppedAt) {
    return 1;
  }
  first->attach(loop, onFirst);
  if (sources() != 2) {
    return 1;
  }
  first.reset();
  b.seekTo(5.0);
  if (sources() != 1 || !wait("remaining engine receives events after peer destruction", [&] {
        return !b.seekPending() && std::abs(b.state().position - 5.0) < 0.3;
      }) || firstEvents != stoppedAt || b.state().queueCount != 1 || !b.state().paused) {
    return 1;
  }
  return 0;
}
