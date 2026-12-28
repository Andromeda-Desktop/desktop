#include "shell/bar/widgets/dock_pill_motion.h"

#include "dock/dock_geometry.h"
#include "render/animation/motion_service.h"
#include "render/scene/node.h"
#include "ui/controls/box.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

  // An icon grows up from its lower edge, out of the pill as out of the dock: its mark stays free.
  constexpr float kIconRiseOrigin = 1.0F;
  constexpr int kLensZ = -2;

} // namespace

DockPillMotion::~DockPillMotion() {
  if (m_animations == nullptr) {
    return;
  }
  for (auto& [name, state] : m_places) {
    cancel(state);
  }
  for (const auto id : {m_lensFadeId, m_zoomId, m_widthId}) {
    m_animations->cancel(id);
  }
  m_animations->cancelForOwner(this);
}

void DockPillMotion::attach(
    Node& pill, AnimationManager* animations, std::function<void()> resized, std::function<void()> redraw
) {
  m_pill = &pill;
  m_animations = animations;
  m_resized = std::move(resized);
  m_redraw = std::move(redraw);
  auto host = std::make_unique<Node>();
  host->setParticipatesInLayout(false);
  host->setHitTestVisible(false);
  host->setZIndex(kLensZ);
  host->setOpacity(0.0F);
  m_lensHost = pill.addChild(std::move(host));
  m_lens.setFlat(colorSpecFromRole(ColorRole::Lens));
  m_lens.attach(*m_lensHost, animations, false, 1.0F);
}

void DockPillMotion::drive(
    AnimationManager::Id& id, float from, float to, const Tokens::Spring& spring, Unit unit, bool spatial,
    std::function<void(float)> set
) {
  if (m_animations == nullptr) {
    set(to);
    return;
  }
  const auto started = m_animations->drive(
      id, from, to, Style::spring(spring), std::move(set), [&id] { id = 0; }, this, 0.0F, unit, spatial
  );
  id = started;
}

void DockPillMotion::cancel(State& state) {
  if (m_animations == nullptr) {
    return;
  }
  for (auto* id : {&state.glideId, &state.enterId, &state.pressId, &state.markId}) {
    m_animations->cancel(std::exchange(*id, 0));
  }
}

bool DockPillMotion::has(std::string_view name) const {
  const auto it = m_places.find(name);
  return it != m_places.end() && it->second.present;
}

void DockPillMotion::setPlaces(std::vector<Place> places, float width, const Metrics& metrics, bool still) {
  m_metrics = metrics;
  // The first places are simply there, and so are those of a pill that had none.
  const bool first = !std::exchange(m_placed, !places.empty()) || still;
  for (auto& [name, state] : m_places) {
    state.present = false;
  }
  for (Place& place : places) {
    const auto [it, added] = m_places.try_emplace(place.name);
    State& state = it->second;
    const float moved = state.at.x - place.x;
    state.at = std::move(place);
    state.present = true;
    if (still) {
      if (m_animations != nullptr) {
        m_animations->cancel(std::exchange(state.glideId, 0));
      }
      state.glide = 0.0F;
    } else if (added && !first) {
      state.enter = 0.0F;
      drive(state.enterId, 0.0F, 1.0F, Tokens::springMove, Unit::Opacity, false, [this, &state](float v) {
        state.enter = v;
        drawTile(state);
      });
    } else if (!added && std::abs(moved) >= 0.5F) {
      // A glide under way keeps its speed: only where it counts from moves.
      state.glide += moved;
      const float speed = m_animations != nullptr ? m_animations->velocity(state.glideId) : 0.0F;
      if (m_animations != nullptr) {
        m_animations->cancel(std::exchange(state.glideId, 0));
        const auto set = [this, &state](float v) {
          state.glide = v;
          drawTile(state);
          if (m_lensFollows && state.at.name == m_active) {
            placeLens(false);
          }
        };
        state.glideId = m_animations->drive(
            0, state.glide, 0.0F, Style::spring(Tokens::springMove), set, [&state] { state.glideId = 0; }, this, speed,
            Unit::Px, true
        );
      } else {
        state.glide = 0.0F;
      }
    }
    drawTile(state);
    drawMark(state);
  }
  std::erase_if(m_places, [this](auto& entry) {
    if (!entry.second.present) {
      cancel(entry.second);
    }
    return !entry.second.present;
  });
  if (!m_active.empty() && !has(m_active)) {
    m_active.clear();
    fadeLens(false);
  } else if (!m_active.empty()) {
    m_lensFollows = still || !m_lens.motion().moving;
    placeLens(!m_lensFollows);
  }
  if (first || m_animations == nullptr) {
    if (m_animations != nullptr) {
      m_animations->cancel(std::exchange(m_widthId, 0));
    }
    m_width = width;
  } else if (width != m_width || m_widthId != 0) {
    drive(m_widthId, m_width, width, Tokens::springMove, Unit::Px, true, [this](float v) {
      m_width = v;
      m_resized();
    });
  }
  drawIcons();
}

void DockPillMotion::takeLeaving(std::unique_ptr<Node> tile, float x, float y) {
  if (m_pill == nullptr || m_animations == nullptr || tile == nullptr || !MotionService::instance().enabled()) {
    return;
  }
  tile->setParticipatesInLayout(false);
  tile->setHitTestVisible(false);
  tile->setZIndex(-1);
  tile->setPosition(x, y);
  Node* node = m_pill->addChild(std::move(tile));
  m_animations->animateSpring(
      node->opacity(), 0.0F, Style::spring(Tokens::springFadeOut),
      [this, node](float v) {
        node->setOpacity(v);
        if (!MotionService::instance().reduced()) {
          node->setTransformOrigin(node->width() * 0.5F, node->height() * 0.5F);
          node->setScale(Tokens::motionFaceScale + (1.0F - Tokens::motionFaceScale) * v);
        }
        m_redraw();
      },
      [this, node] { (void)m_pill->removeChild(node); }, this
  );
}

void DockPillMotion::drawTile(State& state) const {
  Node* tile = state.at.tile;
  if (tile == nullptr) {
    return;
  }
  const bool grows = !MotionService::instance().reduced();
  tile->setTranslation(state.glide, 0.0F);
  tile->setTransformOrigin(tile->width() * 0.5F, tile->height() * 0.5F);
  tile->setScale(state.press * (grows ? state.enter : 1.0F));
  tile->setOpacity(std::clamp(state.enter, 0.0F, 1.0F));
  m_redraw();
}

float DockPillMotion::iconScale(const State& state) const {
  if (m_metrics.zoom <= 1.0F || m_zoom <= 0.0F) {
    return 1.0F;
  }
  const float centre = state.at.x + state.glide + m_metrics.place * 0.5F;
  const float full = shell::dock::hoverZoomScale(m_pointer, centre, m_metrics.place, m_metrics.zoom);
  return 1.0F + (full - 1.0F) * m_zoom;
}

float DockPillMotion::iconScale(std::string_view name) const {
  const auto it = m_places.find(name);
  return it != m_places.end() ? iconScale(it->second) : 1.0F;
}

float DockPillMotion::offset(std::string_view name) const {
  const auto it = m_places.find(name);
  return it != m_places.end() ? it->second.glide : 0.0F;
}

void DockPillMotion::drawIcons() {
  for (auto& [name, state] : m_places) {
    if (Node* icon = state.at.icon; icon != nullptr) {
      icon->setTransformOrigin(icon->width() * 0.5F, icon->height() * kIconRiseOrigin);
      icon->setScale(iconScale(state));
    }
  }
  if (m_redraw) {
    m_redraw();
  }
}

void DockPillMotion::zoomTo(float amount) {
  if (amount > 0.0F && MotionService::instance().reduced()) {
    return;
  }
  drive(
      m_zoomId, m_zoom, amount, amount > 0.0F ? Tokens::springOpen : Tokens::springClose, Unit::Scale, true,
      [this](float v) {
        m_zoom = std::max(0.0F, v);
        drawIcons();
      }
  );
}

void DockPillMotion::pointAt(float x) {
  m_pointer = x;
  if (!std::exchange(m_pointed, true)) {
    zoomTo(1.0F);
  }
  drawIcons();
}

void DockPillMotion::pointerLeft() {
  if (std::exchange(m_pointed, false)) {
    zoomTo(0.0F);
  }
}

void DockPillMotion::press(const std::string& name, bool down) {
  const auto it = m_places.find(name);
  if (it == m_places.end()) {
    return;
  }
  State& state = it->second;
  drive(
      state.pressId, state.press, down ? Tokens::motionPressScaleSmall : 1.0F,
      down ? Tokens::springPress : Tokens::springRelease, Unit::Scale, true,
      [this, &state](float v) {
        state.press = v;
        drawTile(state);
      }
  );
}

void DockPillMotion::setActive(std::string_view name) {
  const bool first = !std::exchange(m_spoke, true);
  if (name == m_active) {
    return;
  }
  const auto next = m_places.find(name);
  if (name.empty() || next == m_places.end()) {
    m_active.clear();
    fadeLens(false);
    return;
  }
  m_active = name;
  // A lens that had left comes back where the app is; one still there travels.
  const bool travels = m_lensHost != nullptr && m_lensHost->opacity() > 0.0F;
  m_lensFollows = !travels;
  placeLens(travels);
  if (first && m_lensHost != nullptr) {
    m_lensHost->setOpacity(1.0F); // a new pill is simply there, its lens with it
    return;
  }
  fadeLens(true);
}

void DockPillMotion::moveTile(std::string_view name, float x) {
  if (const auto it = m_places.find(name); it != m_places.end()) {
    it->second.at.x = x;
    if (name == m_active) {
      m_lensFollows = true;
      placeLens(false);
    }
  }
}

void DockPillMotion::placeLens(bool animate) {
  const auto it = m_places.find(m_active);
  if (it == m_places.end()) {
    return;
  }
  // On its way to an app the lens heads for where that will stand; with its app it goes where the app is.
  const float at = it->second.at.x + (animate ? 0.0F : it->second.glide);
  m_lens.moveTo(
      at + m_metrics.lensInset, at + m_metrics.place - m_metrics.lensInset, m_metrics.lensY, m_metrics.lensHeight,
      m_metrics.lensRadius, animate
  );
  m_redraw();
}

void DockPillMotion::fadeLens(bool in) {
  if (m_lensHost == nullptr) {
    return;
  }
  drive(
      m_lensFadeId, m_lensHost->opacity(), in ? 1.0F : 0.0F, in ? Tokens::springFade : Tokens::springFadeOut,
      Unit::Opacity, false,
      [this](float v) {
        m_lensHost->setOpacity(v);
        m_redraw();
      }
  );
}

void DockPillMotion::setMark(const std::string& name, const Mark& mark) {
  const auto it = m_places.find(name);
  if (it == m_places.end()) {
    return;
  }
  State& state = it->second;
  if (state.markTo == mark) {
    drawMark(state);
    return;
  }
  // The first mark of a place is simply there.
  const bool first = !std::exchange(state.marked, true);
  state.markFrom = state.mark;
  state.markTo = mark;
  if (first || m_animations == nullptr) {
    state.mark = mark;
    drawMark(state);
    return;
  }
  m_animations->cancel(std::exchange(state.markId, 0));
  drive(state.markId, 0.0F, 1.0F, Tokens::springSnap, Unit::Scale, true, [this, &state](float t) {
    const auto mix = [t](float from, float to) { return std::max(0.0F, from + (to - from) * t); };
    state.mark = {
        .width = mix(state.markFrom.width, state.markTo.width),
        .height = mix(state.markFrom.height, state.markTo.height),
        .opacity = std::min(1.0F, mix(state.markFrom.opacity, state.markTo.opacity)),
    };
    drawMark(state);
  });
}

void DockPillMotion::drawMark(State& state) const {
  Box* mark = state.at.mark;
  if (mark == nullptr) {
    return;
  }
  mark->setVisible(state.mark.opacity > 0.0F && state.mark.width > 0.0F);
  mark->setOpacity(state.mark.opacity);
  mark->setSize(state.mark.width, state.mark.height);
  mark->setRadius(state.mark.height * 0.5F);
  mark->setPosition((m_metrics.place - state.mark.width) * 0.5F, m_metrics.markCentre - state.mark.height * 0.5F);
  m_redraw();
}
