#include "mpv_player.h"

#include <chrono>
#include <poll.h>
#include <print>
#include <vector>

int main(int argc, char** argv) {
  if (argc != 3) {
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

  player.load(argv[1], 0.0);
  if (!wait("a file reports seekable", [&] { return state.seekable; })) {
    return 1;
  }
  player.seekTo(3.0);
  if (!player.seekPending() || !wait("a seek on a seekable file lands", [&] { return !player.seekPending(); })) {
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
