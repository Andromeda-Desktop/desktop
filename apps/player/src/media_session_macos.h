#pragma once

#include <memory>

class MpvPlayer;

// The Mac counterpart of MprisServer and the Wayland idle inhibitor: media keys and Control Center drive the player
// through MPRemoteCommandCenter, Now Playing shows its state, and a process activity keeps the display awake.
class MediaSessionMacos {
public:
  explicit MediaSessionMacos(MpvPlayer& player);
  ~MediaSessionMacos();

  MediaSessionMacos(const MediaSessionMacos&) = delete;
  MediaSessionMacos& operator=(const MediaSessionMacos&) = delete;

  // Media keys and Now Playing follow this player from now on.
  void select(MpvPlayer& player);
  // After a player change: publishes Now Playing when the track, status, rate or seek state changed.
  void update(bool seeked);
  void setKeepDisplayAwake(bool awake);

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};
