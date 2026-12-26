#include "mpris_server.h"

#include "core/log.h"
#include "protocols/uri.h"
#include "dbus/session_bus.h"
#include "dbus/caller.h"
#include "dbus/mpris/native_player_present.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib.h>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <vector>

namespace {
  constexpr Logger kLog("mpris");
  const sdbus::ServiceName kBusName{native_player_present::mprisName};
  const sdbus::ObjectPath kPath{"/org/mpris/MediaPlayer2"};
  constexpr std::uint64_t kPresentOwnerCheckUs = 50'000;
  constexpr auto kRoot = "org.mpris.MediaPlayer2";
  constexpr auto kPlayer = "org.mpris.MediaPlayer2.Player";
  const sdbus::ObjectPath kNoTrack{"/org/mpris/MediaPlayer2/TrackList/NoTrack"};

  std::int64_t micros(double seconds) { return static_cast<std::int64_t>(std::llround(seconds * 1e6)); }

  std::string uriFor(const std::string& path) {
    if (path.find("://") != std::string::npos) {
      return path;
    }
    return path.starts_with('/') ? uri::fileUri(path) : path;
  }
  const char* loopName(MpvPlayer::Repeat repeat) {
    return repeat == MpvPlayer::Repeat::One ? "Track" : repeat == MpvPlayer::Repeat::All ? "Playlist" : "None";
  }
} // namespace

std::unique_ptr<MprisServer> MprisServer::tryCreate(SessionBus& bus, MpvPlayer& player, Actions actions) {
  try {
    return std::unique_ptr<MprisServer>(new MprisServer(bus, player, std::move(actions)));
  } catch (const sdbus::Error& error) {
    kLog.warn("continuing without media controls on the session bus: {}", error.what());
    return nullptr;
  }
}

MprisServer::MprisServer(SessionBus& bus, MpvPlayer& player, Actions actions)
    : m_player(player), m_actions(std::move(actions)) {
  m_object = sdbus::createObject(bus.connection(), kPath);
  const auto loaded = [this] { return !m_player.get().state().idle; };
  m_object
      ->addVTable(
          sdbus::registerMethod("Raise").implementedAs([this] {
            if (m_actions.raise) {
              m_actions.raise();
            }
          }),
          sdbus::registerMethod("Quit").implementedAs([this] {
            if (m_actions.quit) {
              m_actions.quit();
            }
          }),
          sdbus::registerProperty("CanQuit").withGetter([] { return true; }),
          sdbus::registerProperty("CanRaise").withGetter([] { return true; }),
          sdbus::registerProperty("HasTrackList").withGetter([] { return false; }),
          sdbus::registerProperty("Identity").withGetter([] { return std::string("Player"); }),
          sdbus::registerProperty("DesktopEntry").withGetter([] { return std::string(native_player_present::appId); }),
          sdbus::registerProperty("SupportedUriSchemes").withGetter([] {
            return std::vector<std::string>{"file", "http", "https"};
          }),
          sdbus::registerProperty("SupportedMimeTypes").withGetter([] {
            return std::vector<std::string>{"video/*", "audio/*"};
          })
      )
      .forInterface(kRoot);
  m_object
      ->addVTable(
          sdbus::registerMethod("Play").implementedAs([this] { m_player.get().setPaused(false); }),
          sdbus::registerMethod("Pause").implementedAs([this] { m_player.get().setPaused(true); }),
          sdbus::registerMethod("PlayPause").implementedAs([this] { m_player.get().togglePause(); }),
          sdbus::registerMethod("Stop").implementedAs([this] { m_player.get().stop(); }),
          sdbus::registerMethod("Next").implementedAs([this] { m_player.get().next(); }),
          sdbus::registerMethod("Previous").implementedAs([this] { m_player.get().previous(); }),
          sdbus::registerMethod("Seek").withInputParamNames("Offset").implementedAs([this](std::int64_t offset) {
            m_player.get().seekBy(static_cast<double>(offset) / 1e6);
          }),
          sdbus::registerMethod("SetPosition")
              .withInputParamNames("TrackId", "Position")
              .implementedAs([this](const sdbus::ObjectPath& track, std::int64_t position) {
                // The spec ignores a stale track id or a position outside the track.
                const double seconds = static_cast<double>(position) / 1e6;
                const auto& state = m_player.get().state();
                if (track == trackId() && seconds >= 0.0 && state.canSeek() && (state.duration <= 0.0 || seconds <= state.duration)) {
                  m_player.get().seekTo(seconds);
                }
              }),
          sdbus::registerMethod("OpenUri").withInputParamNames("Uri").implementedAs([this](const std::string& uri) {
            if (m_actions.openUri) {
              m_actions.openUri(uri);
            }
          }),
          sdbus::registerSignal("Seeked").withParameters<std::int64_t>("Position"),
          sdbus::registerProperty("PlaybackStatus").withGetter([this] { return status(); }),
          sdbus::registerProperty("Rate")
              .withGetter([this] { return m_player.get().state().speed; })
              .withSetter([this](double rate) {
                if (rate == 0.0) {
                  m_player.get().setPaused(true);
                } else {
                  m_player.get().setSpeed(rate);
                }
              }),
          sdbus::registerProperty("MinimumRate").withGetter([] { return MpvPlayer::kMinRate; }),
          sdbus::registerProperty("MaximumRate").withGetter([] { return MpvPlayer::kMaxRate; }),
          sdbus::registerProperty("Metadata").withGetter([this] {
            const MpvPlayer::State& s = m_player.get().state();
            std::map<std::string, sdbus::Variant> meta;
            meta["mpris:trackid"] = sdbus::Variant(s.idle ? kNoTrack : trackId());
            if (!s.idle) {
              meta["mpris:length"] = sdbus::Variant(micros(s.duration));
              const NowPlaying& now = m_actions.nowPlaying();
              meta["xesam:title"] = sdbus::Variant(now.title);
              meta["xesam:url"] = sdbus::Variant(uriFor(s.path));
              if (!now.artist.empty()) {
                meta["xesam:artist"] = sdbus::Variant(std::vector{now.artist});
              }
              if (!now.album.empty()) {
                meta["xesam:album"] = sdbus::Variant(now.album);
              }
              if (now.track > 0) {
                meta["xesam:trackNumber"] = sdbus::Variant(static_cast<std::int32_t>(now.track));
              }
              if (!now.art.empty()) {
                meta["mpris:artUrl"] = sdbus::Variant(uri::fileUri(now.art.string()));
              }
            }
            return meta;
          }),
          sdbus::registerProperty("Volume")
              .withGetter([this] { return m_player.get().state().volume / 100.0; })
              .withSetter([this](double volume) { m_player.get().setVolume(std::clamp(volume, 0.0, 1.3) * 100.0); }), // mpv volume-max 130
          sdbus::registerProperty("Position").withGetter([this] { return micros(m_player.get().state().progress().elapsed()); }),
          sdbus::registerProperty("CanGoNext").withGetter([this] {
            const MpvPlayer::State& st = m_player.get().state();
            return st.queuePos >= 0 && (st.queuePos + 1 < st.queueCount || (st.repeat == MpvPlayer::Repeat::All && st.queueCount > 1));
          }),
          sdbus::registerProperty("Shuffle").withGetter([this] { return m_player.get().state().shuffled; }).withSetter([this](bool shuffle) {
            m_player.get().setShuffled(shuffle);
            update(false); // the order of a queue of one does not change, so mpv reports nothing
          }),
          sdbus::registerProperty("LoopStatus")
              .withGetter([this] { return std::string(loopName(m_player.get().state().repeat)); })
              .withSetter([this](const std::string& loop) {
                for (const auto repeat : {MpvPlayer::Repeat::Off, MpvPlayer::Repeat::One, MpvPlayer::Repeat::All}) {
                  if (loop == loopName(repeat)) {
                    m_player.get().setRepeat(repeat);
                  }
                }
              }),
          sdbus::registerProperty("CanGoPrevious").withGetter([this] { return !m_player.get().state().idle; }),
          sdbus::registerProperty("CanPlay").withGetter(loaded),
          sdbus::registerProperty("CanPause").withGetter(loaded),
          sdbus::registerProperty("CanSeek").withGetter([this] { return m_player.get().state().canSeek(); }),
          sdbus::registerProperty("CanControl").withGetter([] { return true; })
      )
      .forInterface(kPlayer);
  m_object
      ->addVTable(
          sdbus::registerMethod(native_player_present::method)
              .withInputParamNames("activation_token")
              .implementedAs([this, &bus](const std::string& token) {
                if (token.empty() || !m_actions.present) {
                  return;
                }
                auto& connection = bus.connection();
                const auto owner = connection.getUniqueName();
                if (isNameOwner(connection, native_player_present::mprisName, owner, kPresentOwnerCheckUs)
                    && isNameOwner(connection, native_player_present::appId, owner, kPresentOwnerCheckUs)) {
                  m_actions.present(token);
                }
              })
       )
      .forInterface(native_player_present::interface);
  bus.connection().requestName(kBusName);
}

MprisServer::~MprisServer() = default;

sdbus::ObjectPath MprisServer::trackId() const {
  return sdbus::ObjectPath{std::format("/dev/andromeda/Player/track/{}", m_track)};
}

std::string MprisServer::status() const {
  const MpvPlayer::State& s = m_player.get().state();
  if (s.idle) {
    return "Stopped";
  }
  return s.paused || s.eof ? "Paused" : "Playing";
}

void MprisServer::select(MpvPlayer& target) {
  if (&target != &m_player.get()) {
    m_player = target;
    m_rebound = true;
    update(false);
  }
}

void MprisServer::update(bool seeked) {
  const MpvPlayer::State& s = m_player.get().state();
  std::vector<sdbus::PropertyName> changed;
  if (const std::string now = status(); now != m_lastStatus) {
    m_lastStatus = now;
    changed.emplace_back("PlaybackStatus");
    changed.emplace_back("CanPlay");
    changed.emplace_back("CanPause");
  }
  const NowPlaying& now = m_actions.nowPlaying();
  if (m_rebound || s.path != m_lastPath || now != m_lastNow || s.duration != m_lastDuration) {
    if (m_rebound || s.path != m_lastPath) {
      m_rebound = false;
      ++m_track; // a new track id per loaded file (spec: unique per track)
    }
    m_lastPath = s.path;
    m_lastNow = now;
    m_lastDuration = s.duration;
    changed.emplace_back("Metadata");
  }
  if (s.canSeek() != m_lastCanSeek) {
    m_lastCanSeek = s.canSeek();
    changed.emplace_back("CanSeek");
  }
  if (s.shuffled != m_lastShuffled) {
    m_lastShuffled = s.shuffled;
    changed.emplace_back("Shuffle");
  }
  const bool looped = s.repeat != m_lastRepeat;
  if (looped) {
    m_lastRepeat = s.repeat;
    changed.emplace_back("LoopStatus");
  }
  if (looped || s.queuePos != m_lastQueuePos || s.queueCount != m_lastQueueCount) {
    m_lastQueuePos = s.queuePos;
    m_lastQueueCount = s.queueCount;
    changed.emplace_back("CanGoNext");
    changed.emplace_back("CanGoPrevious");
  }
  if (s.speed != m_lastRate) {
    m_lastRate = s.speed;
    changed.emplace_back("Rate");
  }
  if (s.volume != m_lastVolume) {
    m_lastVolume = s.volume;
    changed.emplace_back("Volume");
  }
  // Position is not signalled on its own: clients read it and follow Rate (spec).
  if (!changed.empty()) {
    m_object->emitPropertiesChangedSignal(sdbus::InterfaceName{kPlayer}, changed);
  }
  if (seeked) {
    m_object->emitSignal("Seeked").onInterface(kPlayer).withArguments(micros(s.progress().elapsed()));
  }
}
