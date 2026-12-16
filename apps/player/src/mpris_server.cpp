#include "mpris_server.h"

#include "core/log.h"
#include "protocols/uri.h"
#include "dbus/session_bus.h"
#include "dbus/caller.h"
#include "dbus/mpris/native_player_present.h"
#include "mpv_player.h"

#include <algorithm>
#include <chrono>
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
  constexpr auto kPresentBudget = std::chrono::milliseconds(200);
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
              meta["xesam:title"] = sdbus::Variant(s.title);
              meta["xesam:url"] = sdbus::Variant(uriFor(s.path));
            }
            return meta;
          }),
          sdbus::registerProperty("Volume")
              .withGetter([this] { return m_player.get().state().volume / 100.0; })
              .withSetter([this](double volume) { m_player.get().setVolume(std::clamp(volume, 0.0, 1.3) * 100.0); }), // mpv volume-max 130
          sdbus::registerProperty("Position").withGetter([this] { return micros(m_player.get().state().progress().elapsed()); }),
          sdbus::registerProperty("CanGoNext").withGetter([this] {
            const MpvPlayer::State& st = m_player.get().state();
            return st.queuePos >= 0 && st.queuePos + 1 < st.queueCount;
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
              .withInputParamNames("activation_token", "expected_track")
              .implementedAs([this, &bus](const std::string& token, const sdbus::ObjectPath& expected) {
                if (token.empty() || !m_actions.present || expected != trackId()
                    || m_player.get().state().media.ticket().id != m_lastMedia) {
                  return;
                }
                const auto limit = std::chrono::steady_clock::now() + kPresentBudget;
                m_present = std::make_shared<std::string>(token);
                auto finish = [this, &bus, expected, limit, request = std::weak_ptr(m_present)] {
                  auto grant = request.lock();
                  if (!grant || expected != trackId() || std::chrono::steady_clock::now() >= limit) {
                    return;
                  }
                  auto& connection = bus.connection();
                  const auto owner = connection.getUniqueName();
                  if (isNameOwner(connection, native_player_present::mprisName, owner, kPresentOwnerCheckUs)
                      && isNameOwner(connection, native_player_present::appId, owner, kPresentOwnerCheckUs)
                      && grant == m_present && expected == trackId() && std::chrono::steady_clock::now() < limit) {
                    cancelPresent();
                    m_actions.present(m_player.get(), *grant);
                  }
                };
                if (m_player.get().verifyCurrentMedia(std::move(finish))) {
                  m_presentDeadline.start(kPresentBudget, [this] { m_present.reset(); });
                } else {
                  cancelPresent();
                }
              })
       )
      .forInterface(native_player_present::interface);
  bus.connection().requestName(kBusName);
  // Invalidate even a delayed call that arrives after the same connection regains a name.
  const auto rebound = [this](const auto&, const auto&, const auto&) {
    m_rebound = true;
    update(false);
  };
  m_appWatch = NameOwnerWatch::changes(bus.connection(), native_player_present::appId, rebound);
  m_mprisWatch = NameOwnerWatch::changes(bus.connection(), native_player_present::mprisName, rebound);
}

void MprisServer::cancelPresent() {
  m_present.reset();
  m_presentDeadline.stop();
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
  // A rebound or a fresh load of the same URI invalidates a card from the earlier selection.
  const bool newTrack = m_rebound || s.path != m_lastPath || s.media.ticket().id != m_lastMedia || s.idle != m_lastIdle;
  if (newTrack || s.title != m_lastTitle || s.duration != m_lastDuration) {
    if (newTrack) {
      cancelPresent();
      m_rebound = false;
      m_lastMedia = s.media.ticket().id;
      m_lastIdle = s.idle;
      ++m_track;
    }
    m_lastPath = s.path;
    m_lastTitle = s.title;
    m_lastDuration = s.duration;
    changed.emplace_back("Metadata");
  }
  if (s.canSeek() != m_lastCanSeek) {
    m_lastCanSeek = s.canSeek();
    changed.emplace_back("CanSeek");
  }
  if (s.queuePos != m_lastQueuePos || s.queueCount != m_lastQueueCount) {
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
