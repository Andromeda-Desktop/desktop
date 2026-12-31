#include "mpv_player.h"

#include <chrono>
#include <cmath>
#include <poll.h>
#include <print>
#include <vector>

int main(int argc, char** argv) {
  if (argc != 3 && argc != 4) {
    return 1;
  }
  MpvPlayer player;
  if (!player.initialize()) {
    return 77;
  }
  const auto& state = player.state();
  std::vector<pollfd> fds;
  player.addPollFds(fds);
  const auto wait = [&](const char* what, auto ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    do {
      if (poll(fds.data(), fds.size(), 100) > 0) {
        player.dispatch(fds, 0);
      }
      if (ready()) {
        return true;
      }
    } while (std::chrono::steady_clock::now() < deadline);
    std::println(stderr, "seekable: {}", what);
    return false;
  };

  if (argc == 4) {
    player.load(argv[2], 0.0);
    if (!wait("a cached pipe exposes its buffered portion", [&] {
          return !state.seekable && state.canSeek() && state.position > 0.2 && state.duration > 3.5;
        })) {
      return 1;
    }
    player.setPaused(true);
    if (!wait("pause the cached stream", [&] { return state.paused; })) {
      return 1;
    }
    bool landed = false;
    player.setChangedCallback([&](bool seeked) { landed |= seeked; });
    player.seekTo(3.0);
    const auto near = [&](double target) { return landed && !player.seekPending() && std::abs(state.position - target) < 0.4; };
    if (!wait("a buffered seek lands", [&] { return near(3.0); })) {
      return 1;
    }
    landed = false;
    const double back = state.position - 2.0;
    player.seekBy(-2.0);
    if (!wait("a buffered skip lands", [&] { return near(back); })) {
      return 1;
    }
    player.seekTo(18.0);
    player.seekBy(17.0);
    if (player.seekPending()) {
      std::println(stderr, "seekable: an out-of-cache seek must not hold playback");
      return 1;
    }
    const double before = state.position;
    player.setPaused(false);
    if (!wait("clock still moves after a cache miss", [&] {
          return !player.seekPending() && state.position > before + 0.3 && state.position < before + 1.0;
        })) {
      return 1;
    }
    player.stop();
    return wait("stop revokes cached seeks", [&] { return state.idle && !state.canSeek(); }) ? 0 : 1;
  }

  player.load(argv[1], 0.0);
  if (!wait("a file reports seekable", [&] { return state.seekable; })) {
    return 1;
  }
  player.seekTo(3.0);
  if (!player.seekPending() || !wait("a seek on a seekable file lands", [&] { return !player.seekPending(); })) {
    return 1;
  }

  // The start place is asked for while the file opens.
  bool asked = false;
  player.surround({}, {argv[1]}, [&](const std::string&) {
    player.seekTo(12.0);
    asked = true;
    return 0.0;
  });
  player.next();
  if (!wait("a seek while the file opens lands", [&] {
        return asked && !player.seekPending() && state.position > 11.6 && state.position < 13.5;
      })) {
    return 1;
  }

  player.load(argv[2], 0.0);
  if (!wait("a pipe plays and is not seekable", [&] { return !state.idle && !state.seekable && state.position > 0.2; })) {
    return 1;
  }
  player.seekTo(3.0);
  player.seekBy(1.0);
  if (player.seekPending()) {
    std::println(stderr, "seekable: a seek on a stream that cannot seek stays pending");
    return 1;
  }
  return 0;
}
