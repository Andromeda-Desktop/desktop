#include "shell/lockscreen/clock_shaper.h"

#include "core/blocking_pool.h"

#include <utility>

namespace {

  bool sameInk(const GlassCoverage& a, const GlassCoverage& b) {
    return a.width == b.width
        && a.height == b.height
        && a.pixelWidth == b.pixelWidth
        && a.pixelHeight == b.pixelHeight
        && a.alpha == b.alpha;
  }

} // namespace

ClockShaper::Shaped ClockShaper::shaped(GlassCoverage source, bool moving) {
  GlassCoverage mask = moving ? coarser(source, moving_glass::kMostPixels) : source;
  GlassShape shape = glassShape(mask);
  return {.source = std::move(source), .mask = std::move(mask), .shape = std::move(shape)};
}

void ClockShaper::setClock(GlassClock& clock, bool alone) {
  const bool other = std::exchange(m_clock, &clock) != &clock;
  const bool joined = std::exchange(m_alone, alone) && !alone;
  if (other || (joined && (m_working || m_shaped.coarse()))) {
    m_shaped = {};
    m_shows = false;
    ++m_turn;
  }
}

GlassCoverage ClockShaper::clockGlassMask(Renderer& renderer) const {
  GlassCoverage source = m_clock->clockGlassMask(renderer);
  const bool showed = std::exchange(m_shows, !source.alpha.empty());
  if (!m_shows) {
    return source;
  }
  // Runs while the clock changes or moves; true from the second step on, so that one nudge keeps its points.
  const auto moves = [this] {
    const bool moving = m_rest.active();
    m_rest.start(moving_glass::kRest, [this] {
      if (m_shaped.coarse() && m_ready) {
        m_ready();
      }
    });
    return moving && m_alone;
  };
  if (sameInk(source, m_shaped.source)) {
    const bool moved = source.x != m_shaped.source.x || source.y != m_shaped.source.y;
    for (GlassCoverage* mask : {&m_shaped.source, &m_shaped.mask}) {
      mask->x = source.x;
      mask->y = source.y;
    }
    m_shaped.shape.x = source.x;
    m_shaped.shape.y = source.y;
    if (moved) {
      const bool moving = moves();
      if (moving && !m_working && !m_shaped.coarse() && source.pixelWidth * source.pixelHeight > moving_glass::kMostPixels) {
        start(std::move(source), true);
      }
    } else if (m_shaped.coarse() && !m_working && !m_rest.active()) {
      start(std::move(source), false);
    }
  } else if (!showed) {
    ++m_turn;
    m_shaped = shaped(std::move(source), false);
  } else if (!m_working) {
    const bool moving = moves();
    start(std::move(source), moving);
  }
  return m_shaped.mask;
}

GlassShape ClockShaper::clockGlassShape(const GlassCoverage& mask) const {
  return mask == m_shaped.mask ? m_shaped.shape : glassShape(mask);
}

void ClockShaper::start(GlassCoverage source, bool moving) const {
  m_working = true;
  BlockingPool::instance().run<Shaped>(
      m_alive, [source = std::move(source), moving] { return shaped(source, moving); },
      [this, turn = m_turn](Shaped next) {
        m_working = false;
        if (turn == m_turn) {
          m_shaped = std::move(next);
        }
        if (m_ready) {
          m_ready();
        }
      }
  );
}
