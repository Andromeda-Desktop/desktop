#include "mpris_server.h"
#include "mpv_player.h"
#include "mpv_lib.h"
#include "core/deferred_call.h"
#include "core/timer_manager.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/mpris/native_player_present.h"
#include "dbus/session_bus.h"

#include <cassert>
#include <chrono>
#include <sdbus-c++/sdbus-c++.h>
#include <thread>

int main(int argc, char** argv) {
  using namespace std::chrono_literals;
  assert(argc == 3);
  MpvPlayer a, b;
  if (!a.initialize() || !b.initialize()) {
    return 77;
  }
  SessionBus server, client;
  const sdbus::ServiceName appName{native_player_present::appId};
  server.connection().requestName(appName);
  const auto owner = server.connection().getUniqueName();
  MpvPlayer* selected = &a;
  std::vector<std::string> calls;
  auto media = MprisServer::tryCreate(server, a, {
      .present = [&](const MpvPlayer& player, const std::string& token) {
        assert(&player == selected);
        calls.push_back(token);
      },
  });
  assert(media);
  MprisService service(client, false);
  a.setChangedCallback([&](bool seeked) { if (selected == &a) media->update(seeked); });
  b.setChangedCallback([&](bool seeked) { if (selected == &b) media->update(seeked); });
  bool dispatchPlayers = true;
  const auto wait = [&](auto ready) {
    const auto deadline = std::chrono::steady_clock::now() + 4s;
    do {
      server.processPendingEvents();
      client.processPendingEvents();
      if (dispatchPlayers) {
        a.dispatch({}, 0);
        b.dispatch({}, 0);
      }
      for (auto& deferred : DeferredCall::takePending()) {
        deferred();
      }
      TimerManager::instance().tick();
      if (ready()) {
        return true;
      }
      std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
  };
  const auto settle = [&] {
    const auto until = std::chrono::steady_clock::now() + 60ms;
    assert(wait([&] { return std::chrono::steady_clock::now() >= until; }));
  };
  const auto cardAfter = [&](const std::string& before) {
    assert(wait([&] {
      const auto card = service.activePlayer();
      return card && card->nativePresentOwner == owner && !card->trackId.empty() && card->trackId != before;
    }));
    return *service.activePlayer();
  };
  auto direct = sdbus::createProxy(client.connection(), sdbus::ServiceName{owner}, sdbus::ObjectPath{"/org/mpris/MediaPlayer2"});
  const auto incoming = [&](const std::string& id, const std::string& token) {
    bool answered = false;
    direct->callMethodAsync(native_player_present::method)
        .onInterface(native_player_present::interface)
        .withArguments(token, sdbus::ObjectPath{id})
        .uponReplyInvoke([&](std::optional<sdbus::Error> error) {
          assert(!error);
          answered = true;
        });
    assert(wait([&] { return answered; }));
  };

  assert(a.load(argv[1], 0) && b.load(argv[1], 0));
  assert(wait([&] {
    return a.state().queuePos == 0 && b.state().queuePos == 0 && a.state().duration > 0 && b.state().duration > 0;
  }));
  assert(a.setPaused(true) && b.setPaused(true));
  assert(wait([&] { return a.state().paused && b.state().paused; }));
  assert(wait([&] {
    const auto card = service.activePlayer();
    return card && card->playbackStatus == PlaybackStatus::Paused && card->lengthUs > 0;
  }));
  const auto first = cardAfter("");
  bool oldRefused = false;
  direct->callMethodAsync("Present")
      .onInterface("dev.andromeda.PlayerPresentation1")
      .withArguments(std::string{"legacy"})
      .uponReplyInvoke([&](std::optional<sdbus::Error> error) {
        assert(error && (error->getName() == "org.freedesktop.DBus.Error.UnknownMethod"
                         || error->getName() == "org.freedesktop.DBus.Error.UnknownInterface"));
        oldRefused = true;
      });
  assert(wait([&] { return oldRefused; }));
  assert(calls.empty());
  service.presentNative(first, "first");
  assert(wait([&] { return calls.size() == 1; }));
  assert(calls.front() == "first");

  dispatchPlayers = false;
  incoming(first.trackId, "expired");
  const auto deadline = std::chrono::steady_clock::now() + 300ms;
  assert(wait([&] { return std::chrono::steady_clock::now() >= deadline; }));
  dispatchPlayers = true;
  a.dispatch({}, 0);
  assert(calls.size() == 1);
  dispatchPlayers = false;
  incoming(first.trackId, "host-closed");
  media->cancelPresent();
  dispatchPlayers = true;
  a.dispatch({}, 0);
  assert(calls.size() == 1);
  dispatchPlayers = false;
  incoming(first.trackId, "waiting-on-a");
  service.presentNative(first, "pending-a");
  selected = &b;
  media->select(b);
  dispatchPlayers = true;
  incoming(first.trackId, "stale-a");
  settle();
  const auto other = cardAfter(first.trackId);
  assert(first.sourceUrl == other.sourceUrl && first.title == other.title);
  incoming(other.trackId, "fresh-b");
  assert(wait([&] { return calls.size() >= 2; }) && calls.size() == 2 && calls.back() == "fresh-b");
  selected = &a;
  media->select(a);
  incoming(first.trackId, "stale-a-again");
  incoming(other.trackId, "stale-b");
  settle();
  const auto back = cardAfter(other.trackId);
  assert(back.trackId != first.trackId && calls.size() == 2);
  incoming(back.trackId, "fresh-a");
  assert(wait([&] { return calls.size() >= 3; }) && calls.size() == 3 && calls.back() == "fresh-a");

  const auto before = a.state().media.ticket();
  const auto* lib = a.lib();
  const char* replace[] = {"loadfile", argv[1], "replace", nullptr};
  std::int64_t oldEntry = 0;
  assert(lib->getProperty(a.handle(), "playlist/0/id", MPV_FORMAT_INT64, &oldEntry) >= 0);
  dispatchPlayers = false;
  assert(lib->command(a.handle(), replace) >= 0);
  assert(wait([&] {
    std::int64_t now = 0;
    int playing = 0;
    return lib->getProperty(a.handle(), "playlist/0/id", MPV_FORMAT_INT64, &now) >= 0 && now != oldEntry
        && lib->getProperty(a.handle(), "playlist/0/playing", MPV_FORMAT_FLAG, &playing) >= 0 && playing;
  }));
  incoming(back.trackId, "pending-reload");
  assert(calls.size() == 3 && a.state().media.current(before));
  dispatchPlayers = true;
  assert(wait([&] { return !a.state().media.current(before) && !a.state().idle && a.state().duration > 0; }));
  const auto fresh = cardAfter(back.trackId);
  incoming(back.trackId, "stale-reload");
  settle();
  incoming(fresh.trackId, "fresh-reload");
  assert(wait([&] { return calls.size() >= 4; }) && calls.size() == 4 && calls.back() == "fresh-reload");

  dispatchPlayers = false;
  incoming(fresh.trackId, "pending-owner-loss");
  server.connection().releaseName(appName);
  incoming(fresh.trackId, "lost-owner");
  assert(wait([&] {
    auto card = service.activePlayer();
    return card && card->nativePresentEpoch != fresh.nativePresentEpoch;
  }));
  settle();
  const auto lost = *service.activePlayer();
  assert(lost.trackId != fresh.trackId);
  server.connection().requestName(appName);
  assert(wait([&] {
    const auto card = service.activePlayer();
    return card && card->nativePresentEpoch != lost.nativePresentEpoch && card->trackId != lost.trackId;
  }));
  dispatchPlayers = true;
  a.dispatch({}, 0);
  assert(calls.size() == 4);
  incoming(fresh.trackId, "old-reacquired");
  incoming(lost.trackId, "lost-reacquired");
  service.presentNative(fresh, "old-app-epoch");
  settle();
  assert(calls.size() == 4);
  const auto restored = *service.activePlayer();
  service.presentNative(*service.activePlayer(), "new-app-epoch");
  assert(wait([&] { return calls.size() == 5; }));
  assert(calls.back() == "new-app-epoch");

  a.stop();
  assert(wait([&] { return a.state().idle; }));
  incoming(restored.trackId, "idle");
  incoming("/org/mpris/MediaPlayer2/TrackList/NoTrack", "no-track");
  settle();
  assert(calls.size() == 5);

  // Retire the receiver while the selected engine and pending libmpv reply survive.
  assert(a.load(argv[1], 0));
  assert(wait([&] { return !a.state().idle && a.state().queuePos == 0 && a.state().duration > 0; }));
  const auto last = cardAfter(restored.trackId);
  dispatchPlayers = false;
  incoming(last.trackId, "receiver-retired");
  a.setChangedCallback({});
  b.setChangedCallback({});
  media.reset();
  dispatchPlayers = true;
  settle();
  assert(calls.size() == 5);
}
