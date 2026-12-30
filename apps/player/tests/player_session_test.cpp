#include "player_session.h"

#include "mpv_lib.h"

#include "core/poll_loop.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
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

  using Mode = MpvPlayer::LoadMode;
  using Handoff = MpvPlayer::Handoff;
  const std::vector<std::string> queue{argv[1], argv[1]};
  const std::vector<std::string> next{argv[1]};
  if (sources() != 2 || !first->openDocuments(queue, 0.0, Mode::ReplaceAndPlay)
      || first->openDocuments(next, 0.0, Mode::PrepareHandoff)
      || !wait("first plays before handoff", [&] {
           return !a.state().paused && a.state().position > 0.1 && a.state().queueCount == 2
               && std::ranges::contains(a.state().outputs, "auto", &MpvPlayer::Output::id);
         })) {
    const auto& state = a.state();
    std::println(
        stderr, "paused {}, position {}, queue {}, soundless {}, output {}, {} outputs", state.paused, state.position,
        state.queueCount, state.soundless, state.output, state.outputs.size()
    );
    return 1;
  }

  {
    PlayerSession library;
    library.attach(loop, [](bool) {});
    library.engine().loadList(std::vector<std::string>(1500, argv[1]), false, 1200);
    if (!wait("a long queue arrives whole and starts at the chosen song", [&] {
          const auto& state = library.engine().state();
          return state.queueCount == 1500 && state.queuePos == 1200 && state.position > 0.0;
        })) {
      return 1;
    }
  }

  {
    // A busy sound device: the queue stays at its song until an output opens.
    const std::string options = std::getenv("ANDROMEDA_PLAYER_MPV_OPTIONS");
    setenv("ANDROMEDA_PLAYER_MPV_OPTIONS", "vo=null,vid=no,ao=alsa,audio-device=alsa/missing", 1);
    PlayerSession quiet;
    quiet.attach(loop, [](bool) {});
    MpvPlayer& engine = quiet.engine();
    const auto& state = engine.state();
    engine.loadList(std::vector<std::string>(1500, argv[1]), false, 1200);
    if (!wait("a song without a sound output waits", [&] { return state.soundless && state.paused; })
        || state.queuePos != 1200 || !engine.setPaused(false)
        || !wait("another try that fails is told", [&] { return state.soundFails == 2 && state.paused; })
        || state.queuePos != 1200 || engine.lib()->setPropertyString(engine.handle(), "ao", "null") < 0
        || !engine.setPaused(false) || !wait("the song goes on with an output", [&] {
             return !state.soundless && !state.paused && state.position > 0.1 && state.queuePos == 1200;
           })) {
      std::println(stderr, "player_session: at song {}, {} failed tries", state.queuePos, state.soundFails);
      return 1;
    }
    setenv("ANDROMEDA_PLAYER_MPV_OPTIONS", options.c_str(), 1);
  }

  {
    PlayerSession failed;
    failed.attach(loop, [](bool) {});
    const std::vector<std::string> missing{std::string(argv[1]) + ".missing"};
    const double before = a.state().position;
    if (!failed.openDocuments(missing, 0.0, Mode::PrepareHandoff)
        || !wait("failed handoff leaves first playing", [&] {
             return failed.engine().handoff() == Handoff::Failed && a.state().position > before;
           })
        || failed.engine().finishHandoffFrom(a) || a.state().paused || a.state().queueCount != 2) {
      return 1;
    }
  }

  {
    PlayerSession mixed;
    mixed.attach(loop, [](bool) {});
    const std::vector<std::string> skip{std::string(argv[1]) + ".missing", argv[1]};
    const double before = a.state().position;
    if (!mixed.openDocuments(skip, 0.0, Mode::PrepareHandoff)
        || !wait("a playable second item cannot authorize a failed first item", [&] {
             const auto& state = mixed.engine().state();
             return state.queuePos == 1 && state.duration > 0.0 && state.paused && a.state().position > before;
           })
        || !mixed.engine().state().outputs.empty() || mixed.engine().handoff() != Handoff::Failed || mixed.engine().finishHandoffFrom(a) || a.state().paused) {
      return 1;
    }
  }

  // The ready event and the compositor confirmation are asynchronous. Change
  // the core in between without dispatching property events to the snapshot.
  enum class Change { Unpause, Advance, Replace, Stop };
  PlayerSession pristine;
  for (bool cold : {true, false}) {
    for (auto change : {Change::Unpause, Change::Advance, Change::Replace, Change::Stop}) {
      PlayerSession stale;
      stale.attach(loop, [](bool) {});
      auto& engine = stale.engine();
      if (!stale.openDocuments(queue, 0.0, Mode::PrepareHandoff)
          || !wait("another paused candidate is ready", [&] {
               return engine.handoff() == Handoff::Ready && engine.state().paused && engine.state().queueCount == 2;
             })) {
        return 1;
      }
      const auto* lib = MpvLib::get();
      auto* handle = engine.handle();
      int flag = 0;
      if (lib == nullptr) {
        return 1;
      }
      if (change == Change::Unpause) {
        if (lib->setProperty(handle, "pause", MPV_FORMAT_FLAG, &flag) < 0) {
          return 1;
        }
      } else {
        const char* advance[] = {"playlist-next", "force", nullptr};
        const char* replace[] = {"loadfile", argv[1], "replace", nullptr};
        const char* stop[] = {"stop", nullptr};
        std::int64_t original = 0;
        if (lib->getProperty(handle, "playlist/0/id", MPV_FORMAT_INT64, &original) < 0
            || lib->command(handle, change == Change::Advance ? advance : change == Change::Replace ? replace : stop) < 0) {
          return 1;
        }
        const auto settled = [&] {
          if (change == Change::Stop) {
            return lib->getProperty(handle, "idle-active", MPV_FORMAT_FLAG, &flag) >= 0 && flag;
          }
          std::int64_t id = 0;
          const bool secondItem = change == Change::Advance;
          const char* idKey = secondItem ? "playlist/1/id" : "playlist/0/id";
          const char* playingKey = secondItem ? "playlist/1/playing" : "playlist/0/playing";
          double duration = 0.0;
          return lib->getProperty(handle, idKey, MPV_FORMAT_INT64, &id) >= 0 && id != original
              && lib->getProperty(handle, playingKey, MPV_FORMAT_FLAG, &flag) >= 0 && flag
              && lib->getProperty(handle, "duration", MPV_FORMAT_DOUBLE, &duration) >= 0 && duration > 0.0
              && lib->getProperty(handle, "pause", MPV_FORMAT_FLAG, &flag) >= 0 && flag;
        };
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!settled()) {
          if (std::chrono::steady_clock::now() >= deadline) {
            std::println(stderr, "player_session: change {} did not settle", static_cast<int>(change));
            return 1;
          }
          poll(nullptr, 0, 10);
        }
      }
      int oldPaused = 0;
      if (engine.handoff() != Handoff::Ready || !engine.state().paused
          || engine.finishHandoffFrom(cold ? pristine.engine() : a) || engine.handoff() != Handoff::Failed
          || pristine.engine().ready() || lib->getProperty(a.handle(), "pause", MPV_FORMAT_FLAG, &oldPaused) < 0 || oldPaused) {
        std::println(stderr, "player_session: stale approval for change {} cold={}", static_cast<int>(change), cold);
        return 1;
      }
    }
  }

  const double beforeCancel = a.state().position;
  for (bool stop : {true, false}) {
    PlayerSession cancelled;
    cancelled.attach(loop, [](bool) {});
    if (!cancelled.openDocuments(next, 0.0, Mode::PrepareHandoff)) {
      return 1;
    }
    if (stop) {
      cancelled.engine().stop();
      if (!wait("stop revokes preparation before dispatch", [&] {
            return cancelled.engine().handoff() == Handoff::None && a.state().position > beforeCancel;
          }) || !cancelled.engine().state().outputs.empty() || cancelled.engine().finishHandoffFrom(a)) {
        return 1;
      }
    }
    // The other case destroys the session before any of its load events are dispatched.
  }
  if (sources() != 2 || a.state().paused || a.state().queueCount != 2) {
    return 1;
  }

  if (second.openDocuments({}, 0.0, Mode::PrepareHandoff)
      || !second.openDocuments(next, 0.0, Mode::PrepareHandoff) || b.finishHandoffFrom(a)
      || second.openDocuments(queue, 0.0, Mode::PrepareHandoff)
      || !wait("the new session is ready but paused while the original plays", [&] {
           return b.handoff() == Handoff::Ready && b.state().paused && !a.state().paused;
         })) {
    return 1;
  }
  if (!b.state().outputs.empty()) {
    return 1;
  }
  const auto previousMedia = a.state().media.ticket();
  const auto previousPosition = a.state().position;
  if (b.finishHandoffFrom(b) || !b.finishHandoffFrom(a) || b.finishHandoffFrom(a)
      || !wait("handoff pauses first in place and plays second", [&] {
           return a.state().paused && !b.state().paused && b.state().position > 0.1;
         })
      || !a.state().media.current(previousMedia) || a.state().position + 0.1 < previousPosition
      || a.state().queuePos != 0
      || !wait("callbacks, seekability and independent queue counts", [&] {
           return firstEvents > 0 && secondEvents > 0 && a.state().canSeek() && b.state().canSeek()
                 && a.state().queueCount == 2 && b.state().queueCount == 1
                 && std::ranges::contains(a.state().outputs, "auto", &MpvPlayer::Output::id)
                 && std::ranges::contains(b.state().outputs, "auto", &MpvPlayer::Output::id);
         })) {
    return 1;
  }

  a.setPaused(true);
  b.setPaused(true);
  if (!wait("both engines pause", [&] { return a.state().paused && b.state().paused; })) {
    return 1;
  }
  for (bool cold : {true, false}) {
    PlayerSession prepared;
    prepared.attach(loop, [](bool) {});
    const double held = a.state().position;
    if (!prepared.openDocuments(next, 0.0, Mode::PrepareHandoff)
        || !wait("prepared with paused predecessor", [&] { return prepared.engine().handoff() == Handoff::Ready; })
        || !prepared.engine().finishHandoffFrom(cold ? pristine.engine() : a) || pristine.engine().ready()
        || !wait("play new without resuming paused predecessor", [&] { return prepared.engine().state().position > 0.1; })
        || !a.state().paused || std::abs(a.state().position - held) > 0.1 || a.state().queueCount != 2) {
      return 1;
    }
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
