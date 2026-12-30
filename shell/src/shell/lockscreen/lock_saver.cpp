#include "shell/lockscreen/lock_saver.h"

#include "core/log.h"
#include "platform/surface.h"
#include "render/scene/node.h"
#include "render/scene/wallpaper_node.h"
#include "ui/style.h"

#include <array>
#include <cmath>
#include <utility>

namespace {

  constexpr Logger kLog("lock-saver");
  // Above all of the lock screen but the cover of its transition.
  constexpr int kClockLayer = 900;

  // The clock stands a little elsewhere every minute, so no pixel shows the same line for hours.
  Vec2 drift(std::chrono::steady_clock::duration since, float scale) {
    static constexpr std::array<Vec2, 8> kSteps{{{0, 0}, {5, 3}, {9, 8}, {5, 13}, {0, 16}, {-5, 13}, {-9, 8}, {-5, 3}}};
    const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(since).count();
    const Vec2 step = kSteps[static_cast<std::size_t>(minutes) % kSteps.size()];
    return {std::round(step.x * scale), std::round(step.y * scale)};
  }

} // namespace

LockSaver::LockSaver(Surface& surface, Node& root, Node& background, Node& content, AnimationManager& animations)
    : m_surface(surface), m_background(background), m_content(content), m_animations(animations) {
  auto layer = std::make_unique<Node>();
  layer->setZIndex(kClockLayer);
  layer->setVisible(false);
  m_clockLayer = root.addChild(std::move(layer));
  m_clock.build(*m_clockLayer, animations);
}

LockSaver::~LockSaver() {
  m_animations.cancel(m_fade);
  m_live.reset();
}

void LockSaver::setPace(const LivePace& pace) {
  m_pace = pace;
  if (m_live != nullptr) {
    m_live->setPace(pace);
  }
}

void LockSaver::show(SharedTextureCache* textures, RenderBackend* backend, const TextureCoverage& coverage) {
  if (m_wanted) {
    return;
  }
  m_wanted = true;
  if (m_path.empty() || textures == nullptr || m_picture != nullptr) {
    start();
    return;
  }
  m_lease = textures->acquire({.path = m_path, .coverage = coverage}, backend, [this] { m_surface.requestLayout(); });
  if (m_lease.empty() || m_lease.failed()) {
    kLog.warn("{} does not load; the lock screen's wallpaper stays", m_path);
    m_lease.reset();
    start();
    return;
  }
  // layout() starts it once the picture is there.
  m_surface.requestLayout();
}

void LockSaver::start() {
  m_since = std::chrono::steady_clock::now();
  m_clockLayer->setVisible(m_clockShown);
  m_animations.cancel(m_fade);
  m_fade = m_animations.animateSpring(
      m_shown, 1.0F, Style::spring(Tokens::springAdapt), [this](float shown) { apply(shown); }, [this] { m_fade = 0; }
  );
  m_surface.requestLayout();
}

void LockSaver::hide(bool instant) {
  if (!m_wanted && m_shown <= 0.0F) {
    return;
  }
  m_wanted = false;
  m_animations.cancel(std::exchange(m_fade, 0));
  const auto gone = [this] {
    m_fade = 0;
    m_clockLayer->setVisible(false);
    dropPicture();
  };
  if (instant || m_shown <= 0.0F) {
    apply(0.0F);
    gone();
    return;
  }
  m_fade = m_animations.animateSpring(
      m_shown, 0.0F, Style::spring(Tokens::springClose), [this](float shown) { apply(shown); }, gone
  );
  m_surface.requestRedraw();
}

void LockSaver::apply(float shown) {
  m_shown = shown;
  m_content.setOpacity(1.0F - shown);
  m_content.setVisible(shown < 1.0F);
  if (m_layer != nullptr) {
    m_layer->setOpacity(shown);
  }
  // The letters stay as they are; only a clock of glass changes to ink.
  m_clockLayer->setOpacity(m_clockGlass ? shown : 1.0F);
  if (m_onMove) {
    m_onMove();
  }
  m_surface.requestRedraw();
}

void LockSaver::dropPicture() {
  m_live.reset();
  m_picture = nullptr;
  if (m_layer != nullptr) {
    (void)m_background.removeChild(std::exchange(m_layer, nullptr));
  }
  m_lease.reset();
}

void LockSaver::layout(
    Renderer& renderer, float width, float height, WallpaperFillMode fillMode, const Color& fill,
    const ClockState& clock, const ClockPlacement& place
) {
  if (!m_wanted && m_shown <= 0.0F) {
    return;
  }
  if (m_wanted && m_fade == 0 && m_shown <= 0.0F) {
    if (m_lease.failed()) {
      kLog.warn("{} does not load; the lock screen's wallpaper stays", m_path);
      m_lease.reset();
      start();
    } else if (m_lease.texture().valid()) {
      auto layer = std::make_unique<Node>();
      layer->setZIndex(2); // over the dim of the lock screen's own
      layer->setOpacity(0.0F);
      m_layer = m_background.addChild(std::move(layer));
      m_picture = static_cast<WallpaperNode*>(m_layer->addChild(std::make_unique<WallpaperNode>()));
      m_live = std::make_unique<LivePicture>(m_surface, *m_layer);
      m_live->setPace(m_pace);
      start();
    }
  }
  if (m_picture != nullptr) {
    const TextureHandle texture = m_lease.texture();
    m_layer->setSize(width, height);
    m_picture->setSize(width, height);
    m_picture->setFillMode(fillMode);
    m_picture->setFillColor(Color{fill.r, fill.g, fill.b, 1.0F});
    m_picture->setSources(
        WallpaperSourceKind::Image, texture.id, rgba(0.0F, 0.0F, 0.0F, 1.0F), WallpaperSourceKind::Image, {},
        rgba(0.0F, 0.0F, 0.0F, 1.0F), static_cast<float>(texture.width), static_cast<float>(texture.height), 0.0F, 0.0F
    );
    m_live->show(texture.valid() ? m_path : std::string{}, fillMode);
  }
  if (m_clockShown && m_clockLayer->visible()) {
    ClockState state = clock;
    m_clockGlass = std::exchange(state.clockGlass, false); // the compositor's glass stays with the clock underneath
    m_clock.layout(renderer, state, place);
    const Vec2 step = drift(std::chrono::steady_clock::now() - m_since, place.scale);
    m_clockLayer->setPosition(step.x, step.y);
  }
}

void LockSaver::onGpuReset() {
  if (m_live != nullptr) {
    m_live->onGpuReset();
  }
}
