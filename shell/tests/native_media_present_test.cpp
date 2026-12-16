#include "core/deferred_call.h"
#include "core/timer_manager.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/mpris/native_player_present.h"
#include "dbus/session_bus.h"
#include "system/media_player_open.h"

#include <cassert>
#include <chrono>
#include <map>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
  using namespace std::chrono_literals;
  const sdbus::ObjectPath kPath{"/org/mpris/MediaPlayer2"};

  struct Peer {
    Peer(std::string name, const std::string& desktop, bool ownsApp, bool canPresent)
        : busName(std::move(name)), object(sdbus::createObject(bus.connection(), kPath)) {
      bus.connection().requestName(sdbus::ServiceName{busName});
      if (ownsApp) {
        bus.connection().requestName(sdbus::ServiceName{native_player_present::appId});
      }
      object->addVTable(
          sdbus::registerMethod("Raise").implementedAs([this] { ++raised; }),
          sdbus::registerProperty("CanRaise").withGetter([] { return true; }),
          sdbus::registerProperty("DesktopEntry").withGetter([desktop] { return desktop; })
      ).forInterface("org.mpris.MediaPlayer2");
      object->addVTable(
          sdbus::registerProperty("PlaybackStatus").withGetter([] { return std::string("Paused"); }),
          sdbus::registerProperty("Metadata").withGetter([] {
            return std::map<std::string, sdbus::Variant>{
                {"xesam:title", sdbus::Variant(std::string("Same title"))},
                {"mpris:trackid", sdbus::Variant(sdbus::ObjectPath{"/test/track/1"})}};
          })
      ).forInterface("org.mpris.MediaPlayer2.Player");
      if (canPresent) {
        object->addVTable(sdbus::registerMethod(native_player_present::method)
            .implementedAs([this](const std::string& token, const sdbus::ObjectPath& track) {
              assert(track == "/test/track/1");
              tokens.push_back(token);
            }))
            .forInterface(native_player_present::interface);
      } else {
        object->addVTable(sdbus::registerMethod("Present")
            .implementedAs([this](const std::string& token) { tokens.push_back(token); }))
            .forInterface("dev.andromeda.PlayerPresentation1");
      }
    }

    std::string busName;
    SessionBus bus;
    std::unique_ptr<sdbus::IObject> object;
    int raised = 0;
    std::vector<std::string> tokens;
  };
}

int main() {
  const sdbus::ServiceName appName{native_player_present::appId};
  const std::string primary = native_player_present::mprisName;
  auto selected = std::make_unique<Peer>(primary, native_player_present::appId, true, true);
  Peer other("org.mpris.MediaPlayer2.test_background", "third.party.Desktop", false, true);
  Peer splitOwner("org.mpris.MediaPlayer2.test_other_owner", "third.party.Owner", false, true);
  SessionBus client;
  MprisService mpris(client, false);
  const auto pump = [&] {
    client.processPendingEvents();
    if (selected) {
      selected->bus.processPendingEvents();
    }
    other.bus.processPendingEvents();
    splitOwner.bus.processPendingEvents();
    for (auto& deferred : DeferredCall::takePending()) {
      deferred();
    }
    TimerManager::instance().tick();
    std::this_thread::sleep_for(1ms);
  };
  const auto wait = [&](auto predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    do {
      pump();
      if (predicate()) {
        return true;
      }
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
  };
  const auto settle = [&] {
    const auto until = std::chrono::steady_clock::now() + 150ms;
    while (std::chrono::steady_clock::now() < until) {
      pump();
    }
  };
  const auto hydrated = [&] {
    const auto it = mpris.players().find(primary);
    return it != mpris.players().end() && it->second.nativePresentOwner == selected->bus.connection().getUniqueName();
  };
  assert(wait([&] { return hydrated() && mpris.players().contains(other.busName); }));
  const auto clicked = mpris.players().at(primary);
  assert(mpris.setPinnedPlayerPreference(other.busName));
  assert(mpris.activePlayer()->busName == other.busName);

  auto missing = clicked;
  missing.trackId.clear();
  mpris.presentNative(missing, "missing-track");
  auto stale = clicked;
  stale.trackId = "/test/track/0";
  mpris.presentNative(stale, "stale-track");
  mpris.presentNative(clicked, "fixture-gesture");
  assert(wait([&] { return selected->tokens.size() == 1; }));
  assert(selected->tokens.front() == "fixture-gesture" && other.tokens.empty() && selected->raised == 0);

  mpris.presentNative(mpris.players().at(other.busName), "never-send-other");
  media_player_open::openPlayer(mpris, nullptr, other.busName, "third.party.Desktop", media_player_open::Launch::Never);
  assert(wait([&] { return other.raised == 1; }));
  assert(other.tokens.empty());

  // Same title, same well-known names, new unique owner. An old card does not
  // act on the replacement, even if the owner's name changed before dispatch.
  mpris.presentNative(clicked, "in-flight-stale");
  selected.reset();
  selected = std::make_unique<Peer>(primary, native_player_present::appId, true, true);
  assert(wait(hydrated));
  mpris.presentNative(clicked, "stale-click");
  settle();
  assert(selected->tokens.empty() && selected->raised == 0);

  const auto fresh = mpris.players().at(primary);
  selected->bus.connection().releaseName(appName);
  splitOwner.bus.connection().requestName(appName);
  mpris.presentNative(fresh, "wrong-app-owner");
  settle();
  assert(selected->tokens.empty() && splitOwner.tokens.empty() && selected->raised == 0 && splitOwner.raised == 0);

  splitOwner.bus.connection().releaseName(appName);
  selected->bus.connection().requestName(appName);
  mpris.presentNative(fresh, "");
  settle();
  assert(selected->tokens.empty());

  // A token-only v1 service gets neither Present nor a fallback Raise.
  selected.reset();
  selected = std::make_unique<Peer>(primary, native_player_present::appId, true, false);
  assert(wait(hydrated));
  mpris.presentNative(mpris.players().at(primary), "unsupported");
  settle();
  assert(selected->tokens.empty() && selected->raised == 0 && other.raised == 1);
}
