#include "player_session.h"

#include "core/poll_loop.h"
#if defined(__APPLE__)
#include "video_surface_macos.h"
#else
#include "video_surface.h"
#endif

#include <algorithm>
#include <utility>

PlayerSession::PlayerSession() = default;

PlayerSession::~PlayerSession() { detach(); }

void PlayerSession::attach(PollLoop& loop, std::function<void(bool)> changed) {
  if (m_loop != &loop) {
    detach();
    loop.addSource(&m_engine);
    m_loop = &loop;
  }
  m_engine.setChangedCallback(std::move(changed));
}

void PlayerSession::detach() {
  m_engine.setChangedCallback({});
  if (m_loop != nullptr) {
    m_loop->removeSource(&m_engine);
    m_loop = nullptr;
  }
}

bool PlayerSession::openDocuments(std::span<const std::string> paths, double startSeconds, MpvPlayer::LoadMode mode) {
  if (paths.empty() || std::ranges::any_of(paths, &std::string::empty) || !m_engine.load(paths.front(), startSeconds, mode)) {
    return false;
  }
  for (const auto& path : paths.subspan(1)) {
    if (!m_engine.append(path)) {
      if (mode == MpvPlayer::LoadMode::PrepareHandoff) {
        m_engine.stop();
      }
      return false;
    }
  }
  return true;
}

void PlayerSession::setVideo(std::unique_ptr<VideoSurface> video) { m_video = std::move(video); }

void PlayerSession::clearVideo() { m_video.reset(); }
