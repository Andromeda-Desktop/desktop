#include "core/deferred_call.h"
#include "core/timer_manager.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/session_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <map>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

namespace {
  using namespace std::chrono_literals;
  using Metadata = std::map<std::string, sdbus::Variant>;

  const sdbus::ObjectPath kPath{"/org/mpris/MediaPlayer2"};
  constexpr const char* kName = "org.mpris.MediaPlayer2.test_tracks";
  constexpr const char* kPlayer = "org.mpris.MediaPlayer2.Player";
  constexpr const char* kTrackList = "org.mpris.MediaPlayer2.TrackList";

  sdbus::ObjectPath trackPath(int i) { return sdbus::ObjectPath{"/test/track/" + std::to_string(i)}; }

  Metadata metadata(int i) {
    return {
        {"mpris:trackid", sdbus::Variant(trackPath(i))},
        {"xesam:title", sdbus::Variant("Track " + std::to_string(i))},
        {"xesam:artist", sdbus::Variant(std::vector<std::string>{"Artist " + std::to_string(i)})},
    };
  }

  // A player with a track list, standing on `current`.
  struct Player {
    Player() : object(sdbus::createObject(bus.connection(), kPath)) {
      object->addVTable(
          sdbus::registerProperty("Identity").withGetter([] { return std::string("Tracks"); }),
          sdbus::registerProperty("HasTrackList").withGetter([] { return true; })
      ).forInterface("org.mpris.MediaPlayer2");
      object->addVTable(
          sdbus::registerProperty("PlaybackStatus").withGetter([] { return std::string("Paused"); }),
          sdbus::registerProperty("Metadata").withGetter([this] { return metadata(current); }),
          sdbus::registerProperty("Shuffle").withGetter([this] { return shuffle; })
      ).forInterface(kPlayer);
      object->addVTable(
          sdbus::registerProperty("Tracks").withGetter([this] {
            std::vector<sdbus::ObjectPath> paths;
            for (const int i : tracks) {
              paths.push_back(trackPath(i));
            }
            return paths;
          }),
          sdbus::registerMethod("GetTracksMetadata").implementedAs([this](const std::vector<sdbus::ObjectPath>& ids) {
            std::vector<Metadata> out;
            for (const auto& id : ids) {
              ++metadataReads;
              for (const int i : tracks) {
                if (id == trackPath(i)) {
                  out.push_back(broken ? Metadata{{"xesam:title", sdbus::Variant(7)}} : metadata(i));
                }
              }
            }
            return out;
          }),
          sdbus::registerSignal("TrackRemoved").withParameters<sdbus::ObjectPath>()
      ).forInterface(kTrackList);
      bus.connection().requestName(sdbus::ServiceName{kName});
    }

    void play(int i) {
      current = i;
      object->emitPropertiesChangedSignal(kPlayer, {sdbus::PropertyName{"Metadata"}});
    }

    void setShuffle(bool on) {
      shuffle = on;
      object->emitPropertiesChangedSignal(kPlayer, {sdbus::PropertyName{"Shuffle"}});
    }

    void remove(int i) {
      std::erase(tracks, i);
      object->emitSignal("TrackRemoved").onInterface(kTrackList).withArguments(trackPath(i));
    }

    SessionBus bus;
    std::unique_ptr<sdbus::IObject> object;
    std::vector<int> tracks{1, 2, 3, 4};
    int current = 1;
    bool shuffle = false;
    bool broken = false;
    int metadataReads = 0;
  };
}

int main() {
  Player player;
  SessionBus client;
  MprisService mpris(client, false);
  int changes = 0;
  mpris.setChangeCallback([&] { ++changes; });
  const auto pump = [&] {
    client.processPendingEvents();
    player.bus.processPendingEvents();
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
  const auto next = [&] {
    const auto track = mpris.nextTrack(kName);
    return track.has_value() ? track->title : std::string();
  };

  TEST_CHECK(wait([&] { return next() == "Track 2"; }));
  TEST_CHECK(mpris.nextTrack(kName)->artists == std::vector<std::string>{"Artist 2"});

  player.play(2);
  TEST_CHECK(wait([&] { return next() == "Track 3"; }));

  // In shuffle the list's order says nothing about what comes next.
  player.setShuffle(true);
  TEST_CHECK(wait([&] { return next().empty(); }));
  player.setShuffle(false);
  TEST_CHECK(wait([&] { return next() == "Track 3"; }));

  // The list's own signals are followed while the current track stays.
  const int before = changes;
  player.remove(3);
  TEST_CHECK(wait([&] { return next() == "Track 4"; }));
  TEST_CHECK(changes > before);

  player.play(4);
  TEST_CHECK(wait([&] { return next().empty(); }));

  // A reply that names no track is no next track.
  player.broken = true;
  player.play(1);
  const int reads = player.metadataReads;
  TEST_CHECK(wait([&] { return player.metadataReads > reads; }));
  for (int i = 0; i < 100; ++i) {
    pump();
  }
  TEST_CHECK(next().empty());
  return 0;
}
