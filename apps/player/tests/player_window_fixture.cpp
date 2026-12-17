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
      reply({Decision::Local, hosts.size(), remote.confirm});
      break;
    case 3: // Same live slot, but compositor no longer confirms locality.
      reply({Decision::Local, 0, [&](auto commit) {
        late.start(std::chrono::milliseconds(100), [commit] {
          commit(false);
          commit(true); // A stale duplicate cannot reverse a rejection.
          std::fprintf(stderr, "local confirmation declined\n");
        });
      }});
      break;
    case 4: // Pristine main.
    case 5: // Same main, now busy.
      reply({Decision::Local, 0, remote.confirm});
      break;
    case 6: // Cold: hold PiP open through the stale response.
    case 7: // Warm: restore the original roster before the stale response.
      late.start(std::chrono::milliseconds(1700), [reply, remote, &app, id = attempt, start = std::chrono::steady_clock::now()] {
        // Sample on the UI loop immediately before delivery. Polling the compositor
        // from the shell may only return after this callback has already run.
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
        std::fprintf(stderr, "pre-PiP reply hosts=%zu ms=%lld\n", app.windows().size(), static_cast<long long>(ms));
        reply(remote);
        std::fprintf(stderr, "pre-PiP response %d delivered\n", id);
      });
      break;
    case 8:
      late.start(std::chrono::milliseconds(2300), [reply, remote] {
        reply(remote);
        std::fprintf(stderr, "late response delivered\n");
      });
      break;
    case 9:
      reply({Decision::Cancel});
      break;
    case 12: // Allow the candidate to decode normally, but hold the commit.
      reply({Decision::AllRemote, std::nullopt, [&](auto commit) {
        held = std::move(commit);
        std::fprintf(stderr, "candidate ready but hidden; windows=%zu\n", app.windows().size());
      }});
      break;
    case 13:
      if (hosts.size() == 1 && app.windows().size() == 1 && hosts[0] == app.activeWindow()) {
        std::fprintf(stderr, "committed host is the only window before ordinary Open\n");
      }
      reply({Decision::Legacy});
      if (held) {
        held(true); // A superseded commit arriving late must have no effect.
        held = {};
      }
      break;
    case 14:
      reply({Decision::AllRemote, std::nullopt, [&](auto commit) {
        std::fprintf(stderr, "second candidate ready but hidden; windows=%zu\n", app.windows().size());
        late.start(std::chrono::milliseconds(1700), [commit, &app] {
          std::fprintf(stderr, "second approval after host change; windows=%zu\n", app.windows().size());
          commit(true);
        });
      }});
      break;
    default:
      reply(remote);
      reply(remote); // duplicate reply must be ignored
      break;
    }
  });
  return app.run(argc, argv);
}
