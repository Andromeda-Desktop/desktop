#include "player_app.h"

#include <chrono>
#include <cstdio>

// Noninstalled E2E driver. Only the locality result is scripted; the normal
// D-Bus Open path, dispatcher, windows, playback, and MPRIS server run for real.
int main(int argc, char** argv) {
  using Decision = PlayerApp::Decision;
  int attempt = 0;
  Timer late;
  PlayerApp app([&](const std::string&, std::span<AppWindow* const> hosts, auto reply) {
    std::fprintf(stderr, "resolve %d hosts=%zu\n", ++attempt, hosts.size());
    if (attempt == 1) {
      late.start(std::chrono::milliseconds(2300), [reply] {
        reply(Decision::AllRemote);
        std::fprintf(stderr, "late response delivered\n");
      });
    } else if (attempt == 2) {
      reply(Decision::Cancel);
    } else if (attempt == 5) {
      reply(Decision::Legacy);
    } else {
      reply(Decision::AllRemote);
      reply(Decision::AllRemote); // duplicate reply must be ignored
    }
  });
  return app.run(argc, argv);
}
