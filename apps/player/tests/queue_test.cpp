#include "mpv_player.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <map>
#include <poll.h>
#include <print>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// The folder's videos around the one playing: order, picking, shuffle, and what happens at a file's end.
int main(int argc, char** argv) {
  if (argc != 3) {
    return 1;
  }
  MpvPlayer player;
  if (!player.initialize()) {
    return 77;
  }
  const fs::path clip = argv[1];
  const auto part = [&](int n) {
    const fs::path path = clip.parent_path() / ("part " + std::to_string(n) + ".mkv");
    std::error_code ec;
    fs::create_hard_link(clip, path, ec);
    return path.string();
  };
  const std::vector<std::string> order{part(1), part(2), part(3), part(4), part(5)};
  using Repeat = MpvPlayer::Repeat;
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
    std::println(stderr, "queue: {} (at {} of {}, {:.1f} s, paused {}, eof {})", what, state.queuePos, state.queue.size(),
                 state.position, state.paused, state.eof);
    return false;
  };
  const auto playing = [&](int n) {
    return !state.idle && state.duration > 0.0 && state.path == order[static_cast<std::size_t>(n - 1)];
  };
  const auto nearEnd = [&] {
    player.seekTo(state.duration - 0.4);
    return true;
  };

  player.load(order[2], 0.0);
  if (!wait("the opened part plays", [&] { return playing(3) && state.position > 0.2; })) {
    return 1;
  }
  const double before = state.position;
  std::map<std::string, double> left{{order[3], 2.0}};
  player.surround({order[0], order[1]}, {order[3], order[4]}, [&](const std::string& path) { return left[path]; });
  if (!wait("the folder stands around the part that goes on playing", [&] {
        return state.queue == order && state.queuePos == 2 && state.queueCount == 5 && playing(3) && state.position > before;
      })) {
    return 1;
  }
  player.next();
  if (!wait("the next part starts where it was left", [&] { return playing(4) && state.queuePos == 3 && state.position >= 2.0; })) {
    return 1;
  }
  left[order[2]] = 3.0;
  player.playAt(2);
  if (!wait("a part gone back to starts where it was left, not where it was opened",
            [&] { return playing(3) && state.queuePos == 2 && state.position >= 3.0; })) {
    return 1;
  }
  left.clear();
  player.playAt(0);
  if (!wait("a picked part plays", [&] { return playing(1) && state.queuePos == 0 && state.canSeek(); })) {
    return 1;
  }
  if (!nearEnd() || !wait("the next part follows by itself", [&] { return playing(2) && !state.paused && state.canSeek(); })) {
    return 1;
  }

  player.setShuffled(true);
  if (!wait("shuffle keeps the playing part first", [&] {
        auto sorted = state.queue;
        std::ranges::sort(sorted);
        return state.shuffled && state.queuePos == 0 && playing(2) && state.queue.front() == order[1] && sorted == order;
      })) {
    return 1;
  }
  player.setShuffled(false);
  if (!wait("the old order comes back", [&] { return state.queue == order && state.queuePos == 1 && playing(2); })) {
    return 1;
  }

  player.setAutoAdvance(false);
  if (!nearEnd() || !wait("a part stops at its end", [&] { return state.eof && state.paused && playing(2) && state.queuePos == 1; })) {
    return 1;
  }
  player.next();
  if (!wait("Next after the end plays", [&] { return playing(3) && !state.paused && !state.eof && state.position > 0.2; })) {
    return 1;
  }
  player.setAutoAdvance(true);
  player.setRepeat(Repeat::All);
  player.playAt(4);
  if (!wait("the last part plays", [&] { return state.repeat == Repeat::All && playing(5) && state.canSeek(); })) {
    return 1;
  }
  if (!nearEnd() || !wait("the first part follows the last", [&] { return playing(1) && !state.paused && state.queuePos == 0; })) {
    return 1;
  }
  player.setRepeat(Repeat::Off);
  return wait("repeat is off", [&] { return state.repeat == Repeat::Off; }) ? 0 : 1;
}
