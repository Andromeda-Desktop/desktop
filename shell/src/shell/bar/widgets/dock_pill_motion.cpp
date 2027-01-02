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
  // Of the growth of the icon under the pointer: how far the icons before it come out, half its own growth and that of
  // the next one (hoverZoomScale and hoverSpreadOffsets with the pointer in the middle of an icon, their most).
  constexpr float kSpreadShare = 0.75F;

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
    AnimationManager::Id& id, float from, float to, const Tokens::Spring& spring, Threshold unit, bool spatial,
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
  m_placing = true;
  // The first places are simply there, and so are those of a pill that had none.
  const bool first = !std::exchange(m_placed, !places.empty()) || still;
  for (auto& [name, state] : m_places) {
    state.present = false;
  }
  m_order.clear();
  for (Place& place : places) {
    const auto [it, added] = m_places.try_emplace(place.name);
    State& state = it->second;
    const float moved = state.at.x - place.x;
    state.at = std::move(place);
    state.present = true;
    m_order.push_back(&state);
    if (still) {
      if (m_animations != nullptr) {
        m_animations->cancel(std::exchange(state.glideId, 0));
      }
      state.glide = 0.0F;
    } else if (added && !first) {
      state.enter = 0.0F;
      const Threshold grown = MotionService::instance().reduced() ? Threshold(Unit::Opacity) : Threshold::px(m_metrics.place);
      drive(state.enterId, 0.0F, 1.0F, Tokens::springMove, grown, false, [this, &state](float v) {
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
          drawIcons();
        };
        state.glideId = m_animations->drive(
            0, state.glide, 0.0F, Style::spring(Tokens::springMove), set, [&state] { state.glideId = 0; }, this, speed,
            Unit::Px, true
        );
      } else {
        state.glide = 0.0F;
      }
    }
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
  }
  if (first || m_animations == nullptr) {
    if (m_animations != nullptr) {
      m_animations->cancel(std::exchange(m_widthId, 0));
    }
    m_width = width;
  } else if (width != m_width || m_widthId != 0) {
    drive(m_widthId, m_width, width, Tokens::springMove, Unit::Px, true, [this](float v) {
      m_width = v;
      placeLens(!m_lensFollows);
      m_resized();
    });
  }
  drawIcons();
  m_placing = false;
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
  tile->setTranslation(state.glide + state.spread, 0.0F);
  tile->setTransformOrigin(tile->width() * 0.5F, tile->height() * 0.5F);
  tile->setScale(state.press * (grows ? arrived(state) : 1.0F));
  tile->setOpacity(std::clamp(grows ? arrived(state) : state.enter, 0.0F, 1.0F));
  m_redraw();
}

// A new tile grows once the pill, on the same spring, has come out far enough to hold it.
float DockPillMotion::arrived(const State& state) {
  return std::max(0.0F, (state.enter - Tokens::motionContentGate) / (1.0F - Tokens::motionContentGate));
}

float DockPillMotion::iconScale(std::string_view name) const {
  const auto it = m_places.find(name);
  return it != m_places.end() ? it->second.scale : 1.0F;
}

float DockPillMotion::offset(std::string_view name) const {
  const auto it = m_places.find(name);
  return it != m_places.end() ? it->second.glide + it->second.spread : 0.0F;
}

DockPillMotion::Swell DockPillMotion::spreadIcons() {
  const bool grown = m_zoom > 0.0F && m_metrics.zoom > 1.0F;
  const float icon = m_metrics.icon;
  std::vector<float> scales;
  scales.reserve(m_order.size());
  for (State* state : m_order) {
    const float centre = state->at.x + state->glide + m_metrics.place * 0.5F;
    const float full = grown && state->at.icon != nullptr
        ? shell::dock::hoverZoomScale(m_pointer, centre, m_metrics.place, m_metrics.zoom)
        : 1.0F;
    state->scale = 1.0F + (full - 1.0F) * m_zoom;
    state->spread = 0.0F;
    scales.push_back(state->scale);
  }
  if (!grown || m_order.empty()) {
    return {};
  }
  const std::vector<float> offsets = shell::dock::hoverSpreadOffsets(scales, std::vector<float>(scales.size(), icon));
  float low = 0.0F;
  float high = 0.0F;
  const float first = m_order.front()->at.x;
  const float last = m_order.back()->at.x;
  for (std::size_t i = 0; i < m_order.size(); ++i) {
    State& state = *m_order[i];
    state.spread = offsets[i];
    const float half = icon * (scales[i] - 1.0F) * 0.5F;
    low = std::min(low, state.at.x + state.spread - half - first);
    high = std::max(high, state.at.x + state.spread + half - last);
  }
  // The icons may come out this far on either side; the pill has less room than that and takes its share of it.
  const float furthest = icon * (m_metrics.zoom - 1.0F) * kSpreadShare;
  const float share = std::min(1.0F, m_metrics.swellRoom / furthest);
  return {-low * share, high * share};
}

void DockPillMotion::drawIcons() {
  const Swell swell = spreadIcons();
  for (State* state : m_order) {
    if (Node* icon = state->at.icon; icon != nullptr) {
      icon->setTransformOrigin(icon->width() * 0.5F, icon->height() * kIconRiseOrigin);
      icon->setScale(state->scale);
      icon->setSliding(m_zoom > 0.0F || state->glideId != 0 || state->scale != 1.0F);
    }
    drawTile(*state);
  }
  // Places that moved apart meet in the middle between them: a pointer on its way over the pill is never between apps.
  for (std::size_t i = 0; i < m_order.size(); ++i) {
    const auto reach = [&](std::size_t before) {
      const auto drawn = [](const State& state) { return state.at.x + state.glide + state.spread; };
      return std::max(0.0F, drawn(*m_order[before + 1]) - drawn(*m_order[before]) - m_metrics.place) * 0.5F;
    };
    if (Node* tile = m_order[i]->at.tile; tile != nullptr) {
      tile->setHitTestOutset(
          {.left = i > 0 ? reach(i - 1) : 0.0F, .right = i + 1 < m_order.size() ? reach(i) : 0.0F}
      );
    }
  }
  m_lensFollows = m_lensFollows || !m_lens.motion().moving;
  placeLens(!m_lensFollows);
  if (swell != std::exchange(m_swell, swell) && !m_placing) {
    m_resized();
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
    }
    drawIcons();
  }
}

void DockPillMotion::placeLens(bool animate) {
  const auto it = m_places.find(m_active);
  if (it == m_places.end()) {
    return;
  }
  // On its way to an app the lens heads for where that will stand; with its app it goes where the app is, and keeps
  // round an icon that grows, as in the dock.
  const State& state = it->second;
  const float centre = state.at.x + state.spread + (animate ? 0.0F : state.glide) + m_metrics.place * 0.5F;
  const float half = m_metrics.icon * state.scale * 0.5F;
  const float inset = (m_metrics.place - m_metrics.icon) * 0.5F - m_metrics.lensInset;
  auto lens = shell::dock::lensAround({centre - half, centre + half}, m_metrics.icon, inset);
  if (m_widthId != 0) {
    // While the pill grows the lens keeps as far from its end as from its top.
    lens.end = std::min(lens.end, m_width - m_metrics.lensY);
    lens.start = std::min(lens.start, lens.end - m_metrics.lensHeight);
  }
  m_lens.moveTo(lens.start, lens.end, m_metrics.lensY, m_metrics.lensHeight, m_metrics.lensRadius, animate);
  // With a new app it grows as the tile does.
  m_lensHost->setTransformOrigin(centre, m_metrics.lensY + m_metrics.lensHeight * 0.5F);
  m_lensHost->setScale(animate || MotionService::instance().reduced() ? 1.0F : arrived(state));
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
  drive(state.markId, 0.0F, 1.0F, Tokens::springSnap, Threshold::px(m_metrics.icon), true, [this, &state](float t) {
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
