#include "wallpaper/live_picture.h"

#include "core/files/wallpaper_library.h"
#include "core/log.h"
#include "core/shared_worker.h"
#include "platform/surface.h"
#include "render/live/live_art.h"
#include "render/live/live_svg.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/live_art_node.h"
#include "render/scene/live_scene_node.h"
#include "util/string_utils.h"

#include <algorithm>
#include <expected>
#include <filesystem>
#include <utility>

namespace {

  constexpr Logger kLog("live-wallpaper");
  constexpr double kFadeSeconds = 0.6;
  // A tick asks for the next frame this much early: the frame callback brings it to the screen's own rhythm.
  constexpr double kEarly = 0.004;
  // The longest wait for a picture where nothing visible moves.
  constexpr double kLongest = 1.0;

  using Read = std::expected<std::shared_ptr<const live::Scene>, std::string>;

} // namespace

LivePicture::LivePicture(Surface& surface, Node& parent) : m_surface(surface), m_parent(parent) {}

LivePicture::~LivePicture() { drop(); }

bool LivePicture::takes(const std::string& path) {
  return wallpaper_library::isArt(path)
      || StringUtils::toLower(std::filesystem::path(path).extension().string()) == ".svg";
}

bool LivePicture::shown() const noexcept { return m_scene != nullptr || m_art != nullptr; }

void LivePicture::show(const std::string& path, WallpaperFillMode fillMode) {
  // The other modes draw the picture at its own size or across displays: there it stands still.
  const bool fits = fillMode == WallpaperFillMode::Crop || fillMode == WallpaperFillMode::Fit
      || fillMode == WallpaperFillMode::Stretch;
  // A picture of our own is drawn for the whole screen.
  const bool plays = takes(path) && fits && (fillMode == WallpaperFillMode::Crop || !wallpaper_library::isArt(path));
  const std::string wanted = plays ? path : std::string{};
  if (wanted != m_path) {
    drop();
    m_path = wanted;
    m_still = false;
    m_seconds = 0.0;
  }
  m_fillMode = fillMode;
  if (m_path.empty()) {
    return;
  }
  const auto surfaceWidth = static_cast<float>(m_surface.width());
  const auto surfaceHeight = static_cast<float>(m_surface.height());
  if (m_scene != nullptr) {
    m_scene->setFillMode(fillMode);
    m_scene->setSize(surfaceWidth, surfaceHeight);
  } else if (m_art != nullptr) {
    m_art->setSize(surfaceWidth, surfaceHeight);
  }
  read();
}

void LivePicture::setPace(const LivePace& pace) {
  if (pace == m_pace) {
    return;
  }
  const bool starts = pace.plays && !m_pace.plays;
  m_pace = pace;
  if (!pace.plays) {
    m_next.stop();
    m_lastTick.reset();
  } else if (starts) {
    read();
    m_surface.requestFrameTick();
  }
}

void LivePicture::setCovered(bool covered) {
  if (std::exchange(m_covered, covered) && !covered) {
    m_lastTick.reset();
    m_surface.requestFrameTick();
  }
}

void LivePicture::onGpuReset() {
  if (m_path.empty()) {
    return;
  }
  // A picture of our own starts over: its wind cannot be made for a time long past its start.
  const double seconds = m_art != nullptr ? 0.0 : m_seconds;
  drop();
  m_seconds = seconds;
  read();
}

void LivePicture::read() {
  const auto width = static_cast<int>(m_surface.renderTarget().bufferWidth());
  const auto height = static_cast<int>(m_surface.renderTarget().bufferHeight());
  if (m_path.empty() || !m_pace.plays || width <= 0 || height <= 0) {
    return;
  }
  if (width == m_width && height == m_height && (shown() || m_still || m_reading != nullptr)) {
    return;
  }
  m_width = width;
  m_height = height;
  m_reading = std::make_shared<int>(0);
  if (wallpaper_library::isArt(m_path)) {
    readArt();
    return;
  }
  SharedWorker::instance().post<Read>(
      m_reading, [path = m_path, width, height] { return live::readSvgFile(path, width, height); },
      [this](Read scene) {
        m_reading.reset();
        if (!scene.has_value()) {
          kLog.warn("{} stands still: {}", m_path, scene.error());
        }
        if (!scene.has_value() || *scene == nullptr) {
          m_still = true;
          return;
        }
        start(std::move(*scene));
      }
  );
}

void LivePicture::readArt() {
  using Art = std::shared_ptr<live::Art>;
  SharedWorker::instance().post<Art>(
      m_reading, [path = m_path, width = m_width, height = m_height] { return live::readArt(path, width, height); },
      [this](Art art) {
        m_reading.reset();
        if (art == nullptr) {
          m_still = true;
          return;
        }
        start(std::move(art));
      }
  );
}

void LivePicture::start(std::shared_ptr<const live::Scene> scene) {
  if (m_scene == nullptr) {
    m_scene = static_cast<LiveSceneNode*>(m_parent.addChild(std::make_unique<LiveSceneNode>()));
    m_scene->setOpacity(0.0F);
    m_shownFor = 0.0;
  }
  m_scene->setFillMode(m_fillMode);
  m_scene->setScene(std::move(scene));
  begin();
}

void LivePicture::start(std::shared_ptr<live::Art> art) {
  if (m_art == nullptr) {
    m_art = static_cast<LiveArtNode*>(m_parent.addChild(std::make_unique<LiveArtNode>()));
    m_art->setOpacity(0.0F);
    m_shownFor = 0.0;
  }
  const bool replacesArt = m_art->art() != nullptr;
  m_art->setArt(std::move(art));
  if (replacesArt && m_surface.renderContext() != nullptr) {
    m_surface.renderContext()->scheduleIdleCacheExpiry();
  }
  m_seconds = 0.0;
  begin();
}

void LivePicture::begin() {
  Node& node = m_art != nullptr ? static_cast<Node&>(*m_art) : *m_scene;
  node.setSize(static_cast<float>(m_surface.width()), static_cast<float>(m_surface.height()));
  setSeconds();
  m_lastTick.reset();
  m_surface.requestFrameTick();
}

void LivePicture::setSeconds() {
  if (m_art != nullptr) {
    m_art->setSeconds(m_seconds);
  } else {
    m_scene->setSeconds(m_seconds);
  }
}

void LivePicture::drop() {
  m_reading.reset();
  m_next.stop();
  m_lastTick.reset();
  m_width = 0;
  m_height = 0;
  if (m_art != nullptr) {
    (void)m_parent.removeChild(std::exchange(m_art, nullptr));
    if (m_surface.renderContext() != nullptr) {
      m_surface.renderContext()->scheduleIdleCacheExpiry();
    }
    m_surface.requestRedraw();
  }
  if (m_scene != nullptr) {
    (void)m_parent.removeChild(std::exchange(m_scene, nullptr));
    m_surface.requestRedraw();
  }
}

bool LivePicture::front(const live::Box& box, std::vector<std::uint8_t>& out) const {
  const std::shared_ptr<const live::Art> art = m_art != nullptr ? m_art->art() : nullptr;
  return art != nullptr
      && m_surface.height() > 0
      && art->front(static_cast<float>(m_surface.width()) / static_cast<float>(m_surface.height()), box, out);
}

bool LivePicture::tick() {
  if (!shown() || !m_pace.plays || m_covered) {
    return false;
  }
  const auto now = std::chrono::steady_clock::now();
  double passed = m_lastTick.has_value() ? std::chrono::duration<double>(now - *m_lastTick).count() : 0.0;
  const auto shortest = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
      std::chrono::duration<double>(m_pace.shortest)
  );
  const double early = m_lastTick.has_value() ? std::chrono::duration<double>(m_due - now).count() : 0.0;
  if (early > 2.0 * kEarly) {
    // The surface ticks for another reason too, or the screen is faster than the pace.
    after(early);
    return false;
  }
  // Counted from when this frame was due, not from when it came: a frame drawn early makes no faster pace.
  m_due = (m_lastTick.has_value() && early > -0.5 * m_pace.shortest ? m_due : now) + shortest;
  if (passed > kLongest + 0.2) {
    // It was covered: it goes on from where it was, not from where it would be.
    passed = 0.0;
  }
  m_lastTick = now;
  m_seconds += passed * m_pace.speed;
  setSeconds();
  if (m_shownFor < kFadeSeconds) {
    m_shownFor += passed > 0.0 ? passed : m_pace.shortest;
    Node& node = m_art != nullptr ? static_cast<Node&>(*m_art) : *m_scene;
    node.setOpacity(static_cast<float>(std::clamp(m_shownFor / kFadeSeconds, 0.0, 1.0)));
  }
  m_surface.requestRedraw();
  next();
  return true;
}

void LivePicture::next() {
  double wait = std::chrono::duration<double>(m_due - *m_lastTick).count();
  if (m_scene != nullptr && m_shownFor >= kFadeSeconds) {
    // What it waits beyond the shortest step.
    wait += m_scene->nextFrameIn(
                m_surface.renderTarget().contentScale(), m_pace.shortest * m_pace.speed, kLongest * m_pace.speed
            )
            / m_pace.speed
        - m_pace.shortest;
  }
  if (wait < 1.0 / 50.0) {
    m_next.stop();
    m_surface.requestFrameTick();
    return;
  }
  after(wait);
}

void LivePicture::after(double seconds) {
  const auto wait = std::chrono::milliseconds(std::max(static_cast<int>((seconds - kEarly) * 1000.0), 1));
  m_next.start(wait, [this] { m_surface.requestFrameTick(); });
}
