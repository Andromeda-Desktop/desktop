#include "player_app.h"

#include <chrono>
#include <cstdio>

// Noninstalled E2E driver. Only the locality result is scripted; the normal
// D-Bus Open path, dispatcher, windows, playback, and MPRIS server run for real.
int main(int argc, char** argv) {
  using Decision = PlayerApp::Decision;
  int attempt = 0;
  Timer late;
  std::function<void(bool)> held;
  const PlayerApp::Resolution remote{Decision::AllRemote, std::nullopt, [](auto commit) { commit(true); }};
  PlayerApp app([&](std::span<AppWindow* const> hosts, auto reply) {
    std::fprintf(stderr, "resolve %d hosts=%zu\n", ++attempt, hosts.size());
    switch (attempt) {
    case 1: // Missing index and contradictory replies are never actionable.
      reply({Decision::Local});
      reply(remote);
      break;
    case 2:
      reply({Decision::Local, hosts.size()});
      break;
    case 3: // Pristine main.
    case 4: // Same main, now busy.
      reply({Decision::Local, 0});
      break;
    case 5:
      late.start(std::chrono::milliseconds(1700), [reply, remote] {
        reply(remote);
        std::fprintf(stderr, "pre-PiP response delivered\n");
      });
      break;
    case 6:
      late.start(std::chrono::milliseconds(2300), [reply, remote] {
        reply(remote);
        std::fprintf(stderr, "late response delivered\n");
      });
      break;
    case 7:
      reply({Decision::Cancel});
      break;
    case 10: // Allow the candidate to decode normally, but hold the commit.
      reply({Decision::AllRemote, std::nullopt, [&](auto commit) {
        held = std::move(commit);
        std::fprintf(stderr, "candidate ready; awaiting confirmation\n");
      }});
      break;
    case 11:
      if (hosts.size() == 1 && app.activeWindow() != nullptr && hosts[0] != app.activeWindow()) {
        std::fprintf(stderr, "pending host active before ordinary Open\n");
      }
      reply({Decision::Legacy});
      if (held) {
        held(true); // A superseded commit arriving late must have no effect.
      }
      break;
    default:
      reply(remote);
      reply(remote); // duplicate reply must be ignored
      break;
    }
  });
  return app.run(argc, argv);
}
