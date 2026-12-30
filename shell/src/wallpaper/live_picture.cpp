#include "wallpaper/live_picture.h"

#include "core/log.h"
#include "core/shared_worker.h"
#include "platform/surface.h"
#include "render/live/live_svg.h"
#include "render/render_target.h"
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
  return StringUtils::toLower(std::filesystem::path(path).extension().string()) == ".svg";
}

void LivePicture::show(const std::string& path, WallpaperFillMode fillMode) {
  // The other modes draw the picture at its own size or across displays: there it stands still.
  const bool fits = fillMode == WallpaperFillMode::Crop || fillMode == WallpaperFillMode::Fit
      || fillMode == WallpaperFillMode::Stretch;
  const std::string wanted = fits && takes(path) ? path : std::string{};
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
  if (m_node != nullptr) {
    m_node->setFillMode(fillMode);
    m_node->setSize(static_cast<float>(m_surface.width()), static_cast<float>(m_surface.height()));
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
  const double seconds = m_seconds;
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
  if (width == m_width && height == m_height && (m_node != nullptr || m_still || m_reading != nullptr)) {
    return;
  }
  m_width = width;
  m_height = height;
  m_reading = std::make_shared<int>(0);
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

void LivePicture::start(std::shared_ptr<const live::Scene> scene) {
  if (m_node == nullptr) {
    m_node = static_cast<LiveSceneNode*>(m_parent.addChild(std::make_unique<LiveSceneNode>()));
    m_node->setOpacity(0.0F);
    m_shownFor = 0.0;
  }
  m_node->setSize(static_cast<float>(m_surface.width()), static_cast<float>(m_surface.height()));
  m_node->setFillMode(m_fillMode);
  m_node->setScene(std::move(scene));
  m_node->setSeconds(m_seconds);
  m_lastTick.reset();
  m_surface.requestFrameTick();
}

void LivePicture::drop() {
  m_reading.reset();
  m_next.stop();
  m_lastTick.reset();
  m_width = 0;
  m_height = 0;
  if (m_node != nullptr) {
    (void)m_parent.removeChild(std::exchange(m_node, nullptr));
    m_surface.requestRedraw();
  }
}

void LivePicture::tick() {
  if (m_node == nullptr || !m_pace.plays || m_covered) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  double passed = m_lastTick.has_value() ? std::chrono::duration<double>(now - *m_lastTick).count() : 0.0;
  if (m_lastTick.has_value() && passed < m_pace.shortest - 2.0 * kEarly) {
    // The surface ticks for another reason too, or the screen is faster than the pace.
    after(m_pace.shortest - passed);
    return;
  }
  if (passed > kLongest + 0.2) {
    // It was covered: it goes on from where it was, not from where it would be.
    passed = 0.0;
  }
  m_lastTick = now;
  m_seconds += passed * m_pace.speed;
  m_node->setSeconds(m_seconds);
  if (m_shownFor < kFadeSeconds) {
    m_shownFor += passed > 0.0 ? passed : m_pace.shortest;
    m_node->setOpacity(static_cast<float>(std::clamp(m_shownFor / kFadeSeconds, 0.0, 1.0)));
  }
  m_surface.requestRedraw();
  next();
}

void LivePicture::next() {
  double wait = m_pace.shortest;
  if (m_shownFor >= kFadeSeconds) {
    wait = m_node->nextFrameIn(
               m_surface.renderTarget().contentScale(), m_pace.shortest * m_pace.speed, kLongest * m_pace.speed
           )
        / m_pace.speed;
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
