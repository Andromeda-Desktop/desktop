#pragma once

#include "core/timer_manager.h"
#include "dbus/name_owner_watch.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class MpvPlayer;
class SessionBus;

namespace sdbus {
  class IObject;
  class ObjectPath;
}

// org.mpris.MediaPlayer2 + .Player for the player, on org.mpris.MediaPlayer2.andromeda.Player, so the bar's media
// widget and Link control it with no extra code.
class MprisServer {
public:
  struct Actions {
    std::function<void()> raise;
    std::function<void(const MpvPlayer& selected, const std::string& token)> present;
    std::function<void()> quit;
    std::function<void(const std::string& uri)> openUri;
  };

  [[nodiscard]] static std::unique_ptr<MprisServer> tryCreate(SessionBus& bus, MpvPlayer& player, Actions actions);
  ~MprisServer();

  MprisServer(const MprisServer&) = delete;
  MprisServer& operator=(const MprisServer&) = delete;

  // After a player change: emits PropertiesChanged for what changed, and Seeked after a seek.
  void update(bool seeked);
  void select(MpvPlayer& target);
  void cancelPresent();

private:
  MprisServer(SessionBus& bus, MpvPlayer& player, Actions actions);
  [[nodiscard]] std::string status() const;
  [[nodiscard]] sdbus::ObjectPath trackId() const;

  std::reference_wrapper<MpvPlayer> m_player;
  bool m_rebound = false;
  std::shared_ptr<std::string> m_present;
  Timer m_presentDeadline;
  NameOwnerWatch m_appWatch;
  NameOwnerWatch m_mprisWatch;
  Actions m_actions;
  std::unique_ptr<sdbus::IObject> m_object;
  std::string m_lastStatus;
  std::string m_lastPath;
  std::string m_lastTitle;
  double m_lastDuration = 0.0;
  double m_lastVolume = -1.0;
  double m_lastRate = 1.0;
  bool m_lastCanSeek = false;
  std::uint64_t m_track = 0;
  std::uint64_t m_lastMedia = 0;
  bool m_lastIdle = true;
  std::int64_t m_lastQueuePos = -2;
  std::int64_t m_lastQueueCount = -1;
};
