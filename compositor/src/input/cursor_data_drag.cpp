#include "core/animation_loop.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "input/cursor.h"
#include "layout/scrolling.h"
#include "output/output.h"
#include "output/screens.h"
#include "overview/overview.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "settings/input_settings.h"
// clang-format off
// clang-format on
#include "workspace/workspace.h"


namespace andromeda {

  Workspace* Cursor::dataDragEdgeScrollTarget(double* speed) const {
    *speed = 0;
    const InputSettings::DragEdgeScroll& edge = inputSettings().dragEdgeScroll;
    if (!edge.enabled
        || m_context.model.session.locked()
        || (m_context.above.seat->wlr()->drag == nullptr && !tiledMoveDragActive())
        || (m_context.parts.overview != nullptr && m_context.parts.overview->active())) {
      return nullptr;
    }

    Output* output = m_context.model.screens.at(m_cursor->x, m_cursor->y);
    WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
    Workspace* workspace = group != nullptr ? group->active() : nullptr;
    ScrollingLayout* scrolling = workspace != nullptr ? workspace->scrollingLayout() : nullptr;
    if (scrolling == nullptr || scrolling->columns().empty()) {
      return nullptr;
    }

    const wlr_box area = workspace->usableArea();
    const bool vertical = workspace->scrollingVertical();
    const double origin = vertical ? area.y : area.x;
    const double extent = vertical ? area.height : area.width;
    if (extent <= 0) {
      return nullptr;
    }
    const double trigger = std::min(static_cast<double>(edge.triggerZone), extent / 2.0);
    const double position = vertical ? m_cursor->y : m_cursor->x;
    if (position < origin + trigger) {
      *speed = -edge.maxSpeed * std::clamp((origin + trigger - position) / trigger, 0.0, 1.0);
    } else if (position > origin + extent - trigger) {
      *speed = edge.maxSpeed * std::clamp((position - (origin + extent - trigger)) / trigger, 0.0, 1.0);
    }
    if (*speed == 0) {
      return nullptr;
    }

    const double oldScroll = scrolling->scroll();
    const auto maximum = static_cast<double>(scrolling->maxScroll(workspace->scrollViewportExtent()));
    if (maximum <= 0) {
      return nullptr;
    }
    if ((*speed < 0 && oldScroll <= 0) || (*speed > 0 && oldScroll >= maximum)) {
      return nullptr;
    }
    return workspace;
  }

  void Cursor::updateDataDragEdgeScroll() {
    m_context.above.seat->updateShelfDrag();
    const InputSettings::DragEdgeScroll& edge = inputSettings().dragEdgeScroll;
    double speed = 0;
    Workspace* workspace = dataDragEdgeScrollTarget(&speed);
    const int direction = (speed > 0) - (speed < 0);
    const int previousDirection = (m_dataDragEdgeScrollSpeed > 0) - (m_dataDragEdgeScrollSpeed < 0);
    if (workspace == nullptr) {
      cancelDataDragEdgeScroll();
      return;
    }
    if (workspace == m_dataDragEdgeScrollWorkspace && direction == previousDirection) {
      m_dataDragEdgeScrollSpeed = speed;
      return;
    }
    if (m_dataDragEdgeScrollTimer == nullptr && edge.delayMs > 0) {
      m_dataDragEdgeScrollTimer = wl_event_loop_add_timer(
          wl_display_get_event_loop(m_context.model.device.display()), onDataDragEdgeScrollTimer, this
      );
      if (m_dataDragEdgeScrollTimer == nullptr) {
        return;
      }
    }
    m_dataDragEdgeScrollWorkspace = workspace;
    m_dataDragEdgeScrollOutput = workspace->group()->output();
    m_dataDragEdgeScrollSpeed = speed;
    m_dataDragEdgeScrollLastMsec.reset();
    m_dataDragEdgeScrollPending = edge.delayMs > 0;
    if (m_dataDragEdgeScrollPending) {
      wl_event_source_timer_update(m_dataDragEdgeScrollTimer, edge.delayMs);
    } else {
      m_dataDragEdgeScrollOutput->requestFrame();
    }
  }

  void Cursor::cancelDataDragEdgeScroll() {
    // The timer is armed only while an edge scroll waits; this runs on every drag motion.
    if (std::exchange(m_dataDragEdgeScrollPending, false)) {
      wl_event_source_timer_update(m_dataDragEdgeScrollTimer, 0);
    }
    m_dataDragEdgeScrollWorkspace = nullptr;
    m_dataDragEdgeScrollOutput = nullptr;
    m_dataDragEdgeScrollSpeed = 0;
    m_dataDragEdgeScrollLastMsec.reset();
  }

  int Cursor::onDataDragEdgeScrollTimer(void* data) {
    auto* self = static_cast<Cursor*>(data);
    self->m_dataDragEdgeScrollPending = false;
    double speed = 0;
    if (const Workspace* workspace = self->dataDragEdgeScrollTarget(&speed); workspace != nullptr) {
      workspace->group()->output()->requestFrame();
    } else {
      self->cancelDataDragEdgeScroll();
    }
    return 0;
  }

  Cursor::EdgeScroll::EdgeScroll(Cursor& cursor) : m_cursor(cursor) { m_cursor.m_context.model.animation.add(*this); }

  Cursor::EdgeScroll::~EdgeScroll() { m_cursor.m_context.model.animation.remove(*this); }

  bool Cursor::EdgeScroll::hasActiveAnimations() const {
    return m_cursor.m_dataDragEdgeScrollWorkspace != nullptr && !m_cursor.m_dataDragEdgeScrollPending;
  }

  bool Cursor::EdgeScroll::animatesOn(const Output* output) const {
    return hasActiveAnimations() && m_cursor.m_dataDragEdgeScrollOutput == output;
  }

  bool Cursor::tickDataDragEdgeScroll(double nowMsec) {
    double speed = 0;
    Workspace* workspace = dataDragEdgeScrollTarget(&speed);
    const int direction = (speed > 0) - (speed < 0);
    const int activeDirection = (m_dataDragEdgeScrollSpeed > 0) - (m_dataDragEdgeScrollSpeed < 0);
    if (workspace == nullptr) {
      cancelDataDragEdgeScroll();
      return false;
    }
    if (workspace != m_dataDragEdgeScrollWorkspace || direction != activeDirection) {
      updateDataDragEdgeScroll();
      return m_edgeScroll.hasActiveAnimations();
    }
    m_dataDragEdgeScrollSpeed = speed;

    // A strip still in motion goes on from where it is drawn.
    ScrollingLayout* scrolling = workspace->scrollingLayout();
    const bool first = !m_dataDragEdgeScrollLastMsec.has_value();
    const double elapsed =
        first ? AnimatedValue::firstStep() : AnimatedValue::clockStep(nowMsec - *m_dataDragEdgeScrollLastMsec);
    const double from = first ? workspace->shownScroll() : scrolling->scroll();
    m_dataDragEdgeScrollLastMsec = nowMsec;
    const auto maximum = static_cast<double>(scrolling->maxScroll(workspace->scrollViewportExtent()));
    const double next = std::clamp(from + speed * elapsed / 1000.0, 0.0, maximum);
    if (next != scrolling->scroll()) {
      scrolling->setScroll(next);
      workspace->followScroll();
    }
    return true;
  }

} // namespace andromeda
