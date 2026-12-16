#pragma once

#include "mpv_player.h"

#include <functional>
#include <memory>
#include <span>

class PollLoop;
class VideoSurface;

// Owns one engine and its optional render plane. A Player window (or its PiP)
// decides where to host the plane; moving it must not replace the engine.
class PlayerSession final {
public:
  PlayerSession();
  ~PlayerSession();
  PlayerSession(const PlayerSession&) = delete;
  PlayerSession& operator=(const PlayerSession&) = delete;

  // The loop must outlive the attachment. Attach/detach on its thread.
  void attach(PollLoop& loop, std::function<void(bool)> changed);
  void detach();

  [[nodiscard]] bool openDocuments(std::span<const std::string> paths, double startSeconds, MpvPlayer::LoadMode mode);

  [[nodiscard]] MpvPlayer& engine() noexcept { return m_engine; }
  [[nodiscard]] const MpvPlayer& engine() const noexcept { return m_engine; }
  [[nodiscard]] VideoSurface* video() const noexcept { return m_video.get(); }
  void setVideo(std::unique_ptr<VideoSurface> video);
  void clearVideo();

private:
  PollLoop* m_loop = nullptr;
  MpvPlayer m_engine;
  std::unique_ptr<VideoSurface> m_video; // Must be freed before its mpv engine.
};
