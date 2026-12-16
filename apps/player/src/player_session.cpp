#include "player_session.h"

#include "core/poll_loop.h"
#if defined(__APPLE__)
#include "video_surface_macos.h"
#else
#include "video_surface.h"
#endif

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

void PlayerSession::setVideo(std::unique_ptr<VideoSurface> video) { m_video = std::move(video); }

void PlayerSession::clearVideo() { m_video.reset(); }
