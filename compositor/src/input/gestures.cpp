#include "input/gestures.h"

#include "core/event_time.h"
#include "core/greeter_mode.h"
#include "core/log.h"
#include "core/session_state.h"
#include "layout/scrolling.h"
#include "model/focus_port.h"
#include "output/output.h"
#include "output/screens.h"
#include "overview/navigation.h"
#include "overview/overview.h"
#include "policy/cursor_part.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "policy/server_requests.h"
#include "seat/focus.h"
#include "seat/keybinds.h"
#include "settings/gesture_settings.h"
#include "settings/input_settings.h"
#include "shell_link/desktop_shell.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "surface/gesture_physics.h"
#include "view/view.h"
// clang-format off
#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include "wlr.h"
// clang-format on
#include "workspace/workspace.h"

namespace andromeda {

  namespace {
    constexpr Logger kLog("gestures");
    // Finger travel for a full overview open or close. One workspace of the three-finger switch travels the same
    // distance, so the hand reads one gesture distance on either side of the overview.
    constexpr double kOverviewDistancePx = 300.0;
    // Pinch travel per unit of scale: pinching in to 0.6 opens the overview fully, as a 300 px swipe does.
    constexpr double kPinchDistancePx = kOverviewDistancePx / 0.4;
    // The same for a pinch that runs actions: closing to 0.8 is the travel of their first run.
    constexpr double kPinchActionPx = 300.0;
    // Pinch travel that tells a pinch from a swipe whose fingers spread a little.
    constexpr double kPinchDecidePx = 60.0;
    // Finger travel before a 4-finger gesture moves the overview at all; less is a resting hand, not a request.
    constexpr double kOverviewDeadZonePx = 12.0;
    // Finger travel before the window switcher opens, then per selection step; less is a resting hand.
    constexpr double kAppSwitchOpenPx = 40.0;
    constexpr double kAppSwitchStepPx = 100.0;

    int touchpadGestureDirection(wlr_pointer* pointer) {
      if (const std::optional<bool> naturalSwipe = inputSettings().touchpad.naturalSwipe) {
        return *naturalSwipe ? 1 : -1;
      }
      if (pointer == nullptr || !wlr_input_device_is_libinput(&pointer->base)) {
        return 1;
      }
      libinput_device* device = wlr_libinput_get_device_handle(&pointer->base);
      if (device == nullptr || libinput_device_config_scroll_has_natural_scroll(device) == 0) {
        return 1;
      }
      return libinput_device_config_scroll_get_natural_scroll_enabled(device) != 0 ? 1 : -1;
    }

  } // namespace

  // trampolines (same pattern as Cursor)
  void Gestures::onSwipeBegin(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_swipeBegin);
    self->handleSwipeBegin(data);
  }
  void Gestures::onSwipeUpdate(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_swipeUpdate);
    self->handleSwipeUpdate(data);
  }
  void Gestures::onSwipeEnd(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_swipeEnd);
    self->handleSwipeEnd(data);
  }
  void Gestures::onPinchBegin(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_pinchBegin);
    self->handlePinchBegin(data);
  }
  void Gestures::onPinchUpdate(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_pinchUpdate);
    self->handlePinchUpdate(data);
  }
  void Gestures::onPinchEnd(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_pinchEnd);
    self->handlePinchEnd(data);
  }
  void Gestures::onHoldBegin(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_holdBegin);
    self->handleHoldBegin(data);
  }
  void Gestures::onHoldEnd(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_holdEnd);
    self->handleHoldEnd(data);
  }

  Gestures::Gestures(const PolicyContext& context, wlr_pointer_gestures_v1* pointerGestures)
      : m_context(context), m_pointerGestures(pointerGestures) {
    wlr_cursor* cursor = m_context.above.cursor->wlr();

    m_swipeBegin.notify = onSwipeBegin;
    wl_signal_add(&cursor->events.swipe_begin, &m_swipeBegin);
    m_swipeUpdate.notify = onSwipeUpdate;
    wl_signal_add(&cursor->events.swipe_update, &m_swipeUpdate);
    m_swipeEnd.notify = onSwipeEnd;
    wl_signal_add(&cursor->events.swipe_end, &m_swipeEnd);
    m_pinchBegin.notify = onPinchBegin;
    wl_signal_add(&cursor->events.pinch_begin, &m_pinchBegin);
    m_pinchUpdate.notify = onPinchUpdate;
    wl_signal_add(&cursor->events.pinch_update, &m_pinchUpdate);
    m_pinchEnd.notify = onPinchEnd;
    wl_signal_add(&cursor->events.pinch_end, &m_pinchEnd);
    m_holdBegin.notify = onHoldBegin;
    wl_signal_add(&cursor->events.hold_begin, &m_holdBegin);
    m_holdEnd.notify = onHoldEnd;
    wl_signal_add(&cursor->events.hold_end, &m_holdEnd);
  }

  Gestures::~Gestures() {
    wl_list_remove(&m_swipeBegin.link);
    wl_list_remove(&m_swipeUpdate.link);
    wl_list_remove(&m_swipeEnd.link);
    wl_list_remove(&m_pinchBegin.link);
    wl_list_remove(&m_pinchUpdate.link);
    wl_list_remove(&m_pinchEnd.link);
    wl_list_remove(&m_holdBegin.link);
    wl_list_remove(&m_holdEnd.link);
  }

  void Gestures::cancelForOutput(Output* output) {
    if (m_output == output
        && (m_state == State::Pending
            || m_state == State::Scroll
            || m_state == State::Switch
            || m_state == State::OverviewSelect)) {
      // Hard reset: do NOT call into workspace/group objects (they may be mid-destruction).
      m_output = nullptr;
      m_scrollWorkspace = nullptr;
      m_switchGroup = nullptr;
      m_scrollSource = ScrollSource::None;
      m_state = State::Idle;
    }
  }

  void Gestures::cancelForLayoutChange() {
    if (m_state == State::Idle || m_state == State::Forward) {
      return;
    }
    // The old layout objects are still installed here, so the settling paths in
    // cancelActive() can restore them before they are replaced.
    cancelActive();
    m_output = nullptr;
    m_scrollWorkspace = nullptr;
    m_switchGroup = nullptr;
    m_scrollSource = ScrollSource::None;
    m_state = State::Idle;
  }

  void Gestures::endClientGestures() {
    wlr_seat* seat = m_context.above.seat->wlr();
    if (m_state == State::Forward) {
      wlr_pointer_gestures_v1_send_swipe_end(m_pointerGestures, seat, 0, true);
      m_state = State::Idle;
    }
    if (std::exchange(m_clientPinch, false)) {
      wlr_pointer_gestures_v1_send_pinch_end(m_pointerGestures, seat, 0, true);
    }
    if (std::exchange(m_clientHold, false)) {
      wlr_pointer_gestures_v1_send_hold_end(m_pointerGestures, seat, 0, true);
    }
  }

  Gestures::SwitchPick Gestures::pickSwitchForOverview() {
    if (m_state != State::Switch) {
      return {};
    }
    WorkspaceGroup* group = m_switchGroup;
    Workspace* base = group != nullptr && group->slideActive() ? group->active() : nullptr;
    // Read the release before clearing the state: the filmstrip picks the swipe up from where the fingers left it, and
    // the projection is what decides which row that is.
    const GesturePhysics::StepRelease settle =
        base != nullptr ? switchSettle(monotonicMsec()) : GesturePhysics::StepRelease{};
    m_switchGroup = nullptr;
    m_output = nullptr;
    m_state = State::Idle;
    if (base == nullptr) {
      return {};
    }
    int delta = settle.target;
    Workspace* target = group->slideStep(delta);
    if (target == nullptr) {
      target = base;
      delta = 0;
    }
    return {
        .group = group,
        .target = target,
        .offset = settle.position - delta,
        .velocity = settle.velocity,
    };
  }

  void Gestures::scheduleTrackerFrames() const {
    // Bound surfaces may sit on any output; the frame loop then runs while the tracker is driven.
    for (const auto& output : m_context.model.screens.all()) {
      output->requestFrame();
    }
  }

  void Gestures::cancelActive() {
    switch (m_state) {
    case State::Scroll:
      finishScroll(true, 0);
      break;
    case State::Switch:
      finishSwitch(true, 0);
      break;
    case State::Overview:
      finishOverview(true, 0);
      break;
    case State::Forward:
      // Forward a cancel end so clients see the end.
      wlr_pointer_gestures_v1_send_swipe_end(m_pointerGestures, m_context.above.seat->wlr(), 0, true);
      m_state = State::Idle;
      break;
    case State::OverviewSelect:
      if (Overview* overview = m_context.parts.overview.get()) {
        overview->endNavigation(true, 0, NavigationSource::Swipe);
      }
      m_state = State::Idle;
      break;
    case State::Tracker:
      m_context.model.protocols.dskSurfaces->cancelSwipe();
      m_state = State::Idle;
      break;
    case State::AppSwitch:
      finishAppSwitch(true);
      break;
    case State::PinchOrSwipe:
    case State::Pending:
      dropPending();
      break;
    case State::Actions:
    case State::Idle:
      m_state = State::Idle;
      break;
    }
  }

  bool Gestures::beginScroll(Workspace* workspace, double scale, ScrollSource source) {
    ScrollingLayout* scrolling = workspace != nullptr ? workspace->scrollingLayout() : nullptr;
    if (scrolling == nullptr || scrolling->columns().empty()) {
      return false;
    }
    m_scrollWorkspace = workspace;
    m_viewportPrimary = workspace->scrollViewportExtent();
    m_scrollRest = scrolling->scroll();
    m_scrollRestCentered = scrolling->centeredRest();
    m_scrollStart = workspace->shownScroll();
    const auto bounds = scrolling->scrollBounds(m_viewportPrimary);
    // A strip caught past its end starts there: the fingers bring it back in, not the first frame.
    m_scrollLow = std::min(bounds[0], m_scrollStart);
    m_scrollHigh = std::max(bounds[1], m_scrollStart);
    m_scrollTracker.reset();
    m_scrollScale = scale;
    m_scrollVertical = workspace->scrollingVertical();
    m_scrollSource = source;
    scrolling->setScroll(m_scrollStart);
    workspace->followScroll();
    m_state = State::Scroll;
    return true;
  }

  void Gestures::updateScroll(double delta, uint32_t timeMsec) {
    if (m_state != State::Scroll) {
      return;
    }
    if (m_scrollWorkspace == nullptr) {
      finishScroll(true, timeMsec);
      return;
    }
    WorkspaceGroup* group = m_output != nullptr ? m_output->workspaceGroup() : nullptr;
    const bool overviewPointer = m_scrollSource == ScrollSource::OverviewPointer;
    if (group == nullptr || (!overviewPointer && group->active() != m_scrollWorkspace)) {
      finishScroll(true, timeMsec);
      return;
    }
    ScrollingLayout* scrolling = m_scrollWorkspace->scrollingLayout();
    if (scrolling == nullptr) {
      finishScroll(true, timeMsec);
      return;
    }
    m_scrollTracker.push(delta, timeMsec);
    const double raw = m_scrollStart - m_scrollTracker.pos() * m_scrollScale;
    scrolling->setScroll(GesturePhysics::rubberBand(raw, m_scrollLow, m_scrollHigh, scrollOverscrollLimit()));
    m_scrollWorkspace->followScroll();
  }

  void Gestures::updateSwitch(double travel, uint32_t timeMsec) {
    if (m_state != State::Switch || m_switchGroup == nullptr) {
      return;
    }
    // Natural: swiping toward the negative axis direction moves to the next workspace.
    m_switchTracker.push(-travel * m_naturalScrollDirection, timeMsec);
    const double position = GesturePhysics::rubberBand(
        m_switchStart + m_switchTracker.pos() / kSwipeWorkspacePx, m_switchLow, m_switchHigh,
        GesturePhysics::kOverscrollLimit
    );
    m_switchGroup->slideApply(position);
  }

  GesturePhysics::StepRelease Gestures::switchSettle(uint32_t timeMsec) {
    // Idle time between the last motion event and the release still bleeds speed, so feed a zero-delta sample before
    // reading the tracker. The strip scroll does the same for the same reason.
    m_switchTracker.push(0.0, timeMsec);
    return GesturePhysics::release(
        m_switchTracker, kSwipeWorkspacePx, m_switchStart, m_switchLow, m_switchHigh
    );
  }

  bool Gestures::beginPointerScroll(double lx, double ly) {
    if (m_context.model.session.locked()) {
      return false;
    }
    if (m_state != State::Idle) {
      cancelActive();
    }
    if (Overview* overview = m_context.parts.overview.get(); overview != nullptr && overview->active()) {
      // The row under the pointer, not the active one: the overview pans whichever row the drag started over, and the
      // strip it scrolls always runs across the workspace axis.
      Workspace* workspace = overview->pointerScrollWorkspace(lx, ly);
      WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
      m_output = group != nullptr ? group->output() : nullptr;
      // The workspace shows scaled down, so travel over it covers that much more of the content below it.
      if (m_output == nullptr
          || !beginScroll(workspace, 1.0 / overview->workspaceScale(workspace), ScrollSource::OverviewPointer)) {
        m_output = nullptr;
        return false;
      }
      return true;
    }
    Output* output = m_context.model.screens.fromWlr(m_context.model.screens.preferred());
    Workspace* workspace =
        output != nullptr && output->workspaceGroup() != nullptr ? output->workspaceGroup()->active() : nullptr;
    m_output = output;
    if (!beginScroll(workspace, 1.0, ScrollSource::Pointer)) {
      m_output = nullptr;
      return false;
    }
    return true;
  }

  void Gestures::updatePointerScroll(double dx, double dy, uint32_t timeMsec) {
    if (pointerScrollActive()) {
      updateScroll(m_scrollVertical ? dy : dx, timeMsec);
    }
  }

  void Gestures::endPointerScroll(bool cancelled, uint32_t timeMsec) {
    if (pointerScrollActive()) {
      finishScroll(cancelled, timeMsec);
    }
  }

  // Restore layout/slide state without sending any pointer gesture events; an open window switcher closes.
  // Used when the session locks mid-gesture.
  void Gestures::silentCancel() {
    switch (m_state) {
    case State::Scroll:
      finishScroll(true, 0);
      break;
    case State::Switch:
      finishSwitch(true, 0);
      break;
    case State::Overview:
      finishOverview(true, 0);
      break;
    case State::OverviewSelect:
      if (Overview* overview = m_context.parts.overview.get()) {
        overview->endNavigation(true, 0, NavigationSource::Swipe);
      }
      m_state = State::Idle;
      break;
    case State::Tracker:
      m_context.model.protocols.dskSurfaces->cancelSwipe();
      m_state = State::Idle;
      break;
    case State::AppSwitch:
      finishAppSwitch(true);
      break;
    case State::PinchOrSwipe:
    case State::Pending:
      dropPending();
      break;
    case State::Forward:
    case State::Actions:
    case State::Idle:
      m_state = State::Idle;
      break;
    }
  }

  // ===== Which use a gesture has =====

  GestureUse Gestures::useOf(bool horizontal) const {
    const Output* output = m_context.model.screens.fromWlr(m_context.model.screens.preferred());
    const WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
    const GestureUse use = swipeUse(
        gesturesSettings(), m_fingers, horizontal,
        group != nullptr && group->workspaceAxis() == WorkspaceAxis::Horizontal
    );
    return use == GestureUse::Overview && m_context.parts.overview == nullptr ? GestureUse::None : use;
  }

  bool Gestures::beginSwipe(const wlr_pointer_swipe_begin_event& event) {
    Overview* overview = m_context.parts.overview.get();
    m_fingers = event.fingers;
    m_overviewLanded = false;
    m_overviewWasOpen = overview != nullptr && overview->active();
    const GestureUse sideways = useOf(true);
    const GestureUse upright = useOf(false);
    if (sideways == GestureUse::None && upright == GestureUse::None) {
      return false;
    }
    m_naturalScrollDirection = touchpadGestureDirection(event.pointer);
    m_accumX = 0;
    m_accumY = 0;
    if (upright == GestureUse::Overview) {
      overview->cancelNavigation();
      catchOverview(event.time_msec);
      if (sideways == GestureUse::None) {
        m_state = State::Overview;
        return true;
      }
      m_overviewLanded = true;
    } else if (m_overviewWasOpen && sideways != GestureUse::Actions && upright != GestureUse::Actions) {
      beginOverviewSelect(event.pointer);
      return true;
    }
    // Axis lock chooses between the two uses.
    m_state = State::Pending;
    m_output = nullptr;
    return true;
  }

  void Gestures::catchOverview(uint32_t timeMsec) {
    m_overviewBase = m_context.parts.overview->gestureGrab(&m_overviewHeading, &m_overviewCaught);
    m_overviewTracker.reset();
    m_overviewArmed = false;
    m_deadAlong = 0.0;
    m_deadAcross = 0.0;
    m_overviewBeginMsec = timeMsec;
  }

  void Gestures::beginOverviewSelect(wlr_pointer* pointer) {
    const wlr_cursor* cursor = m_context.above.cursor->wlr();
    m_context.parts.overview->beginNavigation(pointer, NavigationSource::Swipe, cursor->x, cursor->y);
    m_state = State::OverviewSelect;
    m_output = nullptr;
  }

  // A swipe that ends or is cancelled before its axis was known, or that turned out not to move the overview, lets go
  // of an overview its landing stopped.
  void Gestures::dropPending() {
    m_state = State::Idle;
    if (std::exchange(m_overviewLanded, false)) {
      resumeCaughtOverview(m_overviewCaught, m_overviewHeading);
    }
  }

  void Gestures::beginActions(const GestureSettings& gesture) {
    m_actions = gesture.actions;
    m_actionTravel.reset(gesture.repeat);
    m_state = State::Actions;
  }

  void Gestures::updateActions(double travel) {
    const int runs = m_actionTravel.push(travel);
    const std::optional<Keybind>& action = m_actions[runs > 0 ? 1 : 0];
    if (!action) {
      return;
    }
    const Keybind bind = *action;
    for (int run = 0; run < std::abs(runs); ++run) {
      (void)m_context.keybinds.executeKeybindAction(bind, KeybindSource::Input);
    }
  }

  // ===== Swipe handlers =====

  void Gestures::handleSwipeBegin(void* data) {
    m_context.above.cursor->flushMotion();
    auto* event = static_cast<wlr_pointer_swipe_begin_event*>(data);
    kLog.debug("swipe begin {} fingers, state {}", event->fingers, static_cast<int>(m_state));
    m_context.requests.notifyInputActivity();
    m_context.requests.otherInputUsed();
    if (m_context.model.session.locked() || m_context.requests.desktopCovered()) {
      silentCancel();
      return;
    }
    if (pointerScrollActive()) {
      return;
    }
    if (m_state != State::Idle) {
      cancelActive();
    }
    // The login screen has no overview or workspaces: every swipe goes to the greeter.
    if (greeterMode()) {
      m_state = State::Forward;
      wlr_pointer_gestures_v1_send_swipe_begin(
          m_pointerGestures, m_context.above.seat->wlr(), event->time_msec, event->fingers
      );
      return;
    }
    // Our clients' compositor-owned gestures win over compositor gestures inside their source region.
    if (const wlr_seat_pointer_state& pointer = m_context.above.seat->wlr()->pointer_state;
        pointer.focused_surface != nullptr
        && m_context.model.protocols.dskSurfaces != nullptr
        && m_context.model.protocols.dskSurfaces->beginSwipe(
            pointer.focused_surface, pointer.sx, pointer.sy, event->fingers, event->time_msec
        )) {
      m_state = State::Tracker;
      scheduleTrackerFrames();
      return;
    }
    if ((event->fingers == 3 || event->fingers == 4) && beginSwipe(*event)) {
      return;
    }
    m_state = State::Forward;
    wlr_pointer_gestures_v1_send_swipe_begin(
        m_pointerGestures, m_context.above.seat->wlr(), event->time_msec, event->fingers
    );
  }

  void Gestures::handleSwipeUpdate(void* data) {
    auto* event = static_cast<wlr_pointer_swipe_update_event*>(data);
    m_context.requests.notifyMotionActivity();
    if (m_context.model.session.locked()) {
      silentCancel();
      return;
    }
    if (pointerScrollActive()) {
      return;
    }

    if (m_state == State::Tracker) {
      m_context.model.protocols.dskSurfaces->updateSwipe(event->dx, event->dy, event->time_msec);
      scheduleTrackerFrames();
      return;
    }
    if (m_state == State::Forward) {
      wlr_pointer_gestures_v1_send_swipe_update(
          m_pointerGestures, m_context.above.seat->wlr(), event->time_msec, event->dx, event->dy
      );
      return;
    }
    followSwipe(event->pointer, event->dx, event->dy, event->time_msec);
  }

  void Gestures::followSwipe(wlr_pointer* pointer, double dx, double dy, uint32_t timeMsec) {
    switch (m_state) {
    case State::Pending: {
      m_accumX += dx;
      m_accumY += dy;
      const double maxAccum = std::max(std::abs(m_accumX), std::abs(m_accumY));
      if (maxAccum < GesturePhysics::axisLock()) {
        return; // Not enough travel to decide axis.
      }
      // Resolve output.
      wlr_output* wlrOut = m_context.model.screens.preferred();
      Output* out = m_context.model.screens.fromWlr(wlrOut);
      if (out == nullptr || out->workspaceGroup() == nullptr) {
        dropPending();
        return;
      }
      m_output = out;
      // Ties resolve to the vertical component, as they always have.
      const bool horizontalTravel = std::abs(m_accumX) > std::abs(m_accumY);
      m_travelHorizontal = horizontalTravel;
      const GestureUse use = useOf(horizontalTravel);

      if (use == GestureUse::Overview) {
        if (!std::exchange(m_overviewLanded, false)) {
          // A reload changed the use under the fingers.
          m_state = State::Idle;
          return;
        }
        m_state = State::Overview;
        overviewTravel(-m_accumY, m_accumX, timeMsec);
        return;
      }
      dropPending();
      if (use == GestureUse::Actions) {
        const GesturesSettings& gestures = gesturesSettings();
        beginActions(
            m_fingers == 4 ? (horizontalTravel ? gestures.fourHorizontal : gestures.fourVertical)
                           : (horizontalTravel ? gestures.threeHorizontal : gestures.threeVertical)
        );
        updateActions(horizontalTravel ? m_accumX : m_accumY);
        return;
      }
      if (Overview* overview = m_context.parts.overview.get(); overview != nullptr && overview->active()) {
        // No desktop slide behind the overview: the swipe moves its selection. One that opened under the fingers
        // leaves that to the next swipe.
        if (use != GestureUse::None && m_overviewWasOpen && overview->interactive()) {
          beginOverviewSelect(pointer);
          overview->updateNavigation(
              -m_accumX * m_naturalScrollDirection, -m_accumY * m_naturalScrollDirection, timeMsec
          );
        }
        return;
      }
      if (use == GestureUse::None) {
        return;
      }

      if (use == GestureUse::Windows) {
        Workspace* ws = out->workspaceGroup()->active();
        ScrollingLayout* scrolling = ws != nullptr ? ws->scrollingLayout() : nullptr;
        if (ws != nullptr && scrolling == nullptr) {
          // No strip to scroll (floating, dwindle, master): the swipe switches apps, as on Windows.
          const bool vertical = !horizontalTravel;
          (void)beginAppSwitch(vertical, vertical ? m_accumY : m_accumX);
          return;
        }
        if (scrolling == nullptr || scrolling->columns().empty()) {
          return;
        }
        const double scale =
            static_cast<double>(ws->scrollViewportExtent()) / kSwipeViewportPx * m_naturalScrollDirection;
        (void)beginScroll(ws, scale, ScrollSource::Swipe);
      } else {
        WorkspaceGroup* group = out->workspaceGroup();
        const size_t idx = group->active()->index();
        if (!group->slideBegin(idx > 0, idx + 1 < group->workspaceCount())) {
          return;
        }
        m_switchGroup = group;
        m_switchTracker.reset();
        m_switchStart = group->slideProgress();
        // One step either way, and as far back as a slide the fingers caught still has to go.
        m_switchLow = group->slideStep(-1) != nullptr ? -1 : 0;
        m_switchHigh = group->slideStep(1) != nullptr ? 1 : 0;
        while (m_switchLow > m_switchStart && group->slideStep(m_switchLow - 1) != nullptr) {
          --m_switchLow;
        }
        while (m_switchHigh < m_switchStart && group->slideStep(m_switchHigh + 1) != nullptr) {
          ++m_switchHigh;
        }
        m_state = State::Switch;
        // The travel that decided the axis is this gesture's first reading, so the slide moves with the fingers from
        // the frame the lock happens instead of after it.
        updateSwitch(m_travelHorizontal ? dx : dy, timeMsec);
      }
      return;
    }

    case State::Scroll: {
      // Natural: fingers move against the strip axis → content follows them. Past either
      // edge the strip is rubber-banded; the release resolves the overscroll.
      updateScroll(m_travelHorizontal ? dx : dy, timeMsec);
      return;
    }

    case State::Switch: {
      // Another workspace change (a switch, a reorder) can take the slide from the fingers; a switch settles it itself.
      Output* out = m_context.model.screens.fromWlr(m_context.model.screens.preferred());
      const bool taken = m_switchGroup->slideSettling();
      if (out == nullptr || out->workspaceGroup() != m_switchGroup || taken || !m_switchGroup->slideActive()) {
        if (!taken) {
          m_switchGroup->slideFinish();
        }
        m_switchGroup = nullptr;
        m_output = nullptr;
        m_state = State::Idle;
        return;
      }
      updateSwitch(m_travelHorizontal ? dx : dy, timeMsec);
      return;
    }

    case State::OverviewSelect: {
      Overview* overview = m_context.parts.overview.get();
      if (overview == nullptr || !overview->interactive()) {
        // The overview started closing under the fingers; the rest of this swipe belongs to nothing.
        if (overview != nullptr) {
          overview->cancelNavigation();
        }
        m_state = State::Idle;
        return;
      }
      overview->updateNavigation(-dx * m_naturalScrollDirection, -dy * m_naturalScrollDirection, timeMsec);
      return;
    }

    case State::Overview: {
      Overview* overview = m_context.parts.overview.get();
      if (overview == nullptr) {
        m_state = State::Idle;
        return;
      }
      // Swipe up opens, swipe down closes; base is where the gesture started.
      overviewTravel(-dy, dx, timeMsec);
      return;
    }

    case State::AppSwitch:
      if (Overview* overview = m_context.parts.overview.get(); overview != nullptr && overview->active()) {
        finishAppSwitch(true);
        return;
      }
      updateAppSwitch(m_appSwitchVertical ? dy : dx);
      return;

    case State::Actions:
      updateActions(m_travelHorizontal ? dx : dy);
      return;

    case State::PinchOrSwipe:
    case State::Tracker:
    case State::Forward:
    case State::Idle:
      return;
    }
  }

  bool Gestures::beginAppSwitch(bool vertical, double travel) {
    if (m_context.parts.desktopShell == nullptr) {
      return false;
    }
    m_appSwitchVertical = vertical;
    m_appSwitchOpen = false;
    m_appSwitchTravel = 0;
    m_state = State::AppSwitch;
    updateAppSwitch(travel);
    return true;
  }

  // With natural swipe, right or down steps to the next app and left or up to the previous one.
  void Gestures::updateAppSwitch(double travel) {
    DesktopShell* shell = m_context.parts.desktopShell.get();
    if (shell == nullptr) {
      m_state = State::Idle;
      return;
    }
    m_appSwitchTravel += travel * m_naturalScrollDirection;
    if (!m_appSwitchOpen) {
      if (std::abs(m_appSwitchTravel) < kAppSwitchOpenPx) {
        return;
      }
      (void)shell->sendAction(
          m_appSwitchTravel > 0 ? "window-switcher open-next" : "window-switcher open-prev", KeybindSource::Program
      );
      m_appSwitchOpen = true;
      m_appSwitchTravel = 0;
      return;
    }
    while (std::abs(m_appSwitchTravel) >= kAppSwitchStepPx) {
      const bool next = m_appSwitchTravel > 0;
      (void)shell->sendAction(next ? "window-switcher next" : "window-switcher prev", KeybindSource::Program);
      m_appSwitchTravel -= next ? kAppSwitchStepPx : -kAppSwitchStepPx;
    }
  }

  void Gestures::finishAppSwitch(bool cancelled) {
    DesktopShell* shell = m_context.parts.desktopShell.get();
    if (shell != nullptr && m_appSwitchOpen) {
      (void)shell->sendAction(cancelled ? "window-switcher close" : "window-switcher commit", KeybindSource::Program);
    }
    m_appSwitchOpen = false;
    m_state = State::Idle;
  }

  void Gestures::handleSwipeEnd(void* data) {
    auto* event = static_cast<wlr_pointer_swipe_end_event*>(data);
    kLog.debug("swipe end cancelled {}, state {}", event->cancelled, static_cast<int>(m_state));
    m_context.requests.notifyIdleActivity();

    if (m_context.model.session.locked()) {
      silentCancel();
      return;
    }
    if (pointerScrollActive()) {
      return;
    }

    if (m_state == State::Tracker) {
      m_context.model.protocols.dskSurfaces->endSwipe(event->time_msec);
      m_state = State::Idle;
      scheduleTrackerFrames();
      return;
    }
    if (m_state == State::Forward) {
      wlr_pointer_gestures_v1_send_swipe_end(
          m_pointerGestures, m_context.above.seat->wlr(), event->time_msec, event->cancelled
      );
      m_state = State::Idle;
      return;
    }
    endSwipe(event->cancelled, event->time_msec);
  }

  void Gestures::endSwipe(bool cancelled, uint32_t timeMsec) {
    switch (m_state) {
    case State::PinchOrSwipe:
    case State::Pending:
      dropPending();
      return;
    case State::Actions:
      m_state = State::Idle;
      return;
    case State::OverviewSelect:
      if (Overview* overview = m_context.parts.overview.get()) {
        overview->endNavigation(cancelled, timeMsec, NavigationSource::Swipe);
      }
      m_state = State::Idle;
      return;

    case State::Scroll:
      finishScroll(cancelled, timeMsec);
      return;

    case State::Switch:
      finishSwitch(cancelled, timeMsec);
      return;

    case State::Overview:
      finishOverview(cancelled, timeMsec);
      return;

    case State::AppSwitch:
      finishAppSwitch(cancelled);
      return;

    case State::Tracker:
    case State::Forward:
    case State::Idle:
      return;
    }
  }

  // ===== Overview finish (4-finger) =====

  double Gestures::overviewGestureProgress() const {
    return GesturePhysics::rubberBand(
        m_overviewBase + m_overviewTracker.pos() / kOverviewDistancePx, 0.0, 1.0,
        GesturePhysics::kOverscrollLimit
    );
  }

  void Gestures::overviewTravel(double along, double across, uint32_t timeMsec) {
    if (!m_overviewArmed) {
      m_deadAlong += along;
      m_deadAcross += across;
      // Fingers that land fast jitter sideways first: only clearly sideways travel, well past the dead zone, drops the
      // gesture; until then the hand may still turn up or down.
      if (std::abs(m_deadAlong) < kOverviewDeadZonePx) {
        if (std::abs(m_deadAcross) >= 3.0 * kOverviewDeadZonePx && std::abs(m_deadAcross) > 2.0 * std::abs(m_deadAlong)) {
          kLog.debug("overview gesture dropped as sideways: {:.0f} px along, {:.0f} px across", m_deadAlong, m_deadAcross);
          m_state = State::Idle;
          m_overviewPinch = false;
          resumeCaughtOverview(m_overviewCaught, m_overviewHeading);
        }
        return;
      }
      if (std::abs(m_deadAcross) > 2.0 * std::abs(m_deadAlong)) {
        return;
      }
      m_overviewArmed = true;
      kLog.debug(
          "overview {} armed {} ms after the fingers landed", m_overviewPinch ? "pinch" : "swipe",
          timeMsec - m_overviewBeginMsec
      );
      along = m_deadAlong - std::copysign(kOverviewDeadZonePx, m_deadAlong);
    }
    m_overviewTracker.push(along, timeMsec);
    if (Overview* overview = m_context.parts.overview.get()) {
      overview->gestureUpdate(overviewGestureProgress());
    }
  }

  void Gestures::resumeCaughtOverview(bool& caught, int heading) {
    if (!std::exchange(caught, false)) {
      return;
    }
    Overview* overview = m_context.parts.overview.get();
    // A close or open started while the fingers rested (Esc, a card click) owns the motion now.
    if (overview != nullptr && overview->active() && !overview->zoomAnimating()) {
      overview->gestureEnd(heading, 0.0);
    }
  }

  void Gestures::finishOverview(bool cancelled, uint32_t timeMsec) {
    m_state = State::Idle;
    m_overviewPinch = false;
    const bool armed = std::exchange(m_overviewArmed, false);
    const double deadAlong = std::exchange(m_deadAlong, 0.0);
    const double deadAcross = std::exchange(m_deadAcross, 0.0);
    Overview* overview = m_context.parts.overview.get();
    if (overview == nullptr || !armed) {
      kLog.debug("overview gesture ended before it armed: {:.0f} px along, {:.0f} px across", deadAlong, deadAcross);
      resumeCaughtOverview(m_overviewCaught, m_overviewHeading);
      return;
    }
    m_overviewCaught = false;
    // Rulebook 7.7: a cancel settles on the state nearest the drawn position.
    int stop = static_cast<int>(std::lround(std::clamp(overviewGestureProgress(), 0.0, 1.0)));
    double velocity = 0.0;
    if (!cancelled) {
      m_overviewTracker.push(0.0, timeMsec);
      const GesturePhysics::StepRelease release = GesturePhysics::release(
          m_overviewTracker, kOverviewDistancePx, m_overviewBase, 0.0, 1.0
      );
      stop = GesturePhysics::overviewStop(release, m_overviewTracker.velocity());
      // Speed away from the target (after an overscroll) would first carry the zoom further out; the spring starts
      // from rest instead.
      velocity = (stop - release.position) * release.velocity > 0.0 ? release.velocity : 0.0;
    }
    kLog.debug(
        "overview release: cancelled {}, base {}, travel {:.0f} px, finger {:.0f} px/s, stop {}", cancelled,
        m_overviewBase, m_overviewTracker.pos(), m_overviewTracker.velocity(), stop
    );
    overview->gestureEnd(stop, velocity);
  }

  // ===== Scroll finish (Step 5) =====

  void Gestures::finishScroll(bool cancelled, uint32_t timeMsec) {
    Workspace* workspace = m_scrollWorkspace.get();
    Output* output = m_output;
    m_state = State::Idle;
    m_scrollSource = ScrollSource::None;
    m_scrollWorkspace = nullptr;
    m_output = nullptr;
    if (workspace == nullptr) {
      return;
    }
    ScrollingLayout* scrolling = workspace->scrollingLayout();
    if (scrolling == nullptr) {
      return;
    }
    WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
    if (group == nullptr || group->active() != workspace) {
      cancelled = true;
    }
    if (cancelled) {
      scrolling->setScroll(m_scrollRest, m_scrollRestCentered);
      workspace->markArrange(true);
      return;
    }

    // Idle time between the last motion event and the release still bleeds speed, so feed a zero-delta sample before
    // reading the tracker.
    m_scrollTracker.push(0.0, timeMsec);

    const double currentScroll = scrolling->scroll();
    // Damped like the travel, so a release past the strip end settles on the end column.
    const double projected = GesturePhysics::rubberBand(m_scrollStart - m_scrollTracker.projectedEndPos() * m_scrollScale,
                                                        m_scrollLow, m_scrollHigh, scrollOverscrollLimit());
    const double velocity = -m_scrollTracker.velocity()
        * m_scrollScale
        * GesturePhysics::rubberBandDerivative(m_scrollStart - m_scrollTracker.pos() * m_scrollScale, m_scrollLow,
                                               m_scrollHigh, scrollOverscrollLimit());

    const auto columnCount = static_cast<int>(scrolling->columns().size());

    // Snapping points are each column's resting offsets (ScrollingLayout::snapScrolls). Release settles on the point
    // closest to the projected position, so a flick commits whatever column it would decelerate past, not merely the
    // one under the fingers.
    int best = -1;
    double bestDist = 1e18;
    double bestSnap = currentScroll;
    for (int i = 0; i < columnCount; ++i) {
      for (const double snap : scrolling->snapScrolls(i, m_viewportPrimary)) {
        const double dist = std::abs(snap - projected);
        if (dist < bestDist) {
          bestDist = dist;
          bestSnap = snap;
          best = i;
        }
      }
    }

    // Focus the outermost column fully visible at the snap in the travel direction: wide viewports
    // show several columns, and the hand expects the farthest one it swiped toward.
    const bool forward = projected >= currentScroll;
    if (forward) {
      for (int i = best + 1; i < columnCount; ++i) {
        const auto x = static_cast<double>(scrolling->columnX(i, m_viewportPrimary));
        const auto w = static_cast<double>(scrolling->columnWidth(i, m_viewportPrimary));
        if (x < bestSnap || x + w > bestSnap + static_cast<double>(m_viewportPrimary)) {
          break;
        }
        best = i;
      }
    } else {
      for (int i = best - 1; i >= 0; --i) {
        const auto x = static_cast<double>(scrolling->columnX(i, m_viewportPrimary));
        const auto w = static_cast<double>(scrolling->columnWidth(i, m_viewportPrimary));
        if (x < bestSnap || x + w > bestSnap + static_cast<double>(m_viewportPrimary)) {
          break;
        }
        best = i;
      }
    }

    if (best < 0) {
      workspace->ensureFocusedVisible();
      workspace->markArrange(true);
      return;
    }

    // Park the strip exactly on the chosen snap before selecting its column. Gesture focus must keep this placement
    // instead of revealing the column again from the overscrolled position.
    scrolling->setScroll(bestSnap);
    workspace->releaseScroll(velocity);

    View* focused = workspace->focusedView();
    if (focused != nullptr && scrolling->columnOf(focused) == best) {
      // Settle on the column already focused: no side to derive, since focus lands where it started. The pair of the
      // last focus move is the one to judge, and a pair that fits keeps the snap.
      workspace->reevaluateFocusedColumn();
      workspace->markArrange(true);
    } else if (!scrolling->columns()[static_cast<size_t>(best)].views.empty()) {
      // A tab group is entered on the tab it shows, as a directional focus move enters it.
      View* target = columnEntry(scrolling->columns()[static_cast<size_t>(best)]);
      m_context.focus.focusView(target, FocusReason::Gesture);
      workspace->markArrange(true);
    } else {
      workspace->ensureFocusedVisible();
      workspace->markArrange(true);
    }
  }

  // ===== Switch finish (Step 6) =====

  void Gestures::finishSwitch(bool cancelled, uint32_t timeMsec) {
    if (m_switchGroup == nullptr || !m_switchGroup->slideActive() || m_switchGroup->slideSettling()) {
      m_switchGroup = nullptr;
      m_output = nullptr;
      m_state = State::Idle;
      return;
    }
    int delta = 0;
    double velocity = 0.0;
    if (!cancelled) {
      const GesturePhysics::StepRelease settle = switchSettle(timeMsec);
      delta = settle.target;
      velocity = settle.velocity;
    }
    m_switchGroup->slideSettle(delta, velocity);
    if (delta != 0) {
      m_context.above.cursor->clearConstraint();
      m_context.focus.refocus(m_output);
      m_context.above.cursor->refocusAfterSceneChange();
    }
    m_switchGroup = nullptr;
    m_output = nullptr;
    m_state = State::Idle;
  }

  // ===== Pinch handlers =====

  void Gestures::handlePinchBegin(void* data) {
    m_context.above.cursor->flushMotion();
    auto* event = static_cast<wlr_pointer_pinch_begin_event*>(data);
    kLog.debug("pinch begin {} fingers, state {}", event->fingers, static_cast<int>(m_state));
    m_context.requests.notifyInputActivity();
    m_context.requests.otherInputUsed();
    if (m_context.model.session.locked() || m_context.requests.desktopCovered()) {
      return;
    }
    if (const wlr_seat_pointer_state& pointer = m_context.above.seat->wlr()->pointer_state;
        pointer.focused_surface != nullptr
        && m_context.model.protocols.dskSurfaces != nullptr
        && m_context.model.protocols.dskSurfaces->beginPinch(
            pointer.focused_surface, pointer.sx, pointer.sy, event->fingers, event->time_msec
        )) {
      m_trackerPinch = true;
      scheduleTrackerFrames();
      return;
    }
    if (event->fingers == 4 && m_state == State::Idle && beginPinch(*event)) {
      return;
    }
    m_clientPinch = true;
    wlr_pointer_gestures_v1_send_pinch_begin(
        m_pointerGestures, m_context.above.seat->wlr(), event->time_msec, event->fingers
    );
  }

  // Four fingers closing or opening; two- and three-finger pinches stay with apps. False when no four-finger gesture
  // has a use.
  bool Gestures::beginPinch(const wlr_pointer_pinch_begin_event& event) {
    Overview* overview = m_context.parts.overview.get();
    m_fingers = event.fingers;
    m_pinchSwipe = false;
    m_actionPinch = false;
    m_overviewLanded = false;
    m_overviewWasOpen = overview != nullptr && overview->active();
    const GestureUse sideways = useOf(true);
    const GestureUse upright = useOf(false);
    const GestureUse pinch = pinchOf();
    if (sideways == GestureUse::None && upright == GestureUse::None && pinch == GestureUse::None) {
      return false;
    }
    m_naturalScrollDirection = touchpadGestureDirection(event.pointer);
    m_accumX = 0;
    m_accumY = 0;
    m_pinchScale = 1.0;
    m_output = nullptr;
    if (pinch == GestureUse::Overview || upright == GestureUse::Overview) {
      overview->cancelNavigation();
      catchOverview(event.time_msec);
      if (pinch == upright && sideways == GestureUse::None) {
        // Whether the hand closes or moves up, it means the overview.
        m_state = State::Overview;
        m_overviewPinch = true;
        return true;
      }
      m_overviewLanded = true;
    }
    m_state = State::PinchOrSwipe;
    return true;
  }

  GestureUse Gestures::pinchOf() const {
    const GestureUse use = pinchUse(gesturesSettings());
    return use == GestureUse::Overview && m_context.parts.overview == nullptr ? GestureUse::None : use;
  }

  // libinput reports a 4-finger swipe as a pinch when the fingers spread a little, so the larger of the two travels
  // says which one the hand means.
  void Gestures::decidePinch(const wlr_pointer_pinch_update_event& event) {
    m_accumX += event.dx;
    m_accumY += event.dy;
    const double closing = (1.0 - event.scale) * kPinchDistancePx;
    const double moving = std::max(std::abs(m_accumX), std::abs(m_accumY));
    if (moving >= 2.0 * GesturePhysics::axisLock() && moving > std::abs(closing)) {
      m_pinchSwipe = true;
      m_state = State::Pending;
      followSwipe(event.pointer, 0.0, 0.0, event.time_msec);
      return;
    }
    if (std::abs(closing) < kPinchDecidePx || std::abs(closing) <= moving) {
      return;
    }
    const GestureUse use = pinchOf();
    if (use == GestureUse::Overview && std::exchange(m_overviewLanded, false)) {
      m_state = State::Overview;
      m_overviewPinch = true;
      m_pinchScale = event.scale;
      overviewTravel(closing, 0.0, event.time_msec);
      return;
    }
    dropPending();
    if (use == GestureUse::Actions) {
      m_actionPinch = true;
      beginActions(gesturesSettings().fourPinch);
      m_pinchScale = event.scale;
      updateActions((event.scale - 1.0) * kPinchActionPx);
    }
  }

  void Gestures::handlePinchUpdate(void* data) {
    auto* event = static_cast<wlr_pointer_pinch_update_event*>(data);
    m_context.requests.notifyMotionActivity();
    if (m_context.model.session.locked()) {
      return;
    }
    if (m_trackerPinch) {
      m_context.model.protocols.dskSurfaces->updatePinch(event->scale, event->time_msec);
      scheduleTrackerFrames();
      return;
    }
    if (m_pinchSwipe) {
      followSwipe(event->pointer, event->dx, event->dy, event->time_msec);
      return;
    }
    if (m_state == State::PinchOrSwipe) {
      decidePinch(*event);
      return;
    }
    if (m_actionPinch) {
      if (m_state == State::Actions) {
        updateActions((event->scale - m_pinchScale) * kPinchActionPx);
        m_pinchScale = event->scale;
      }
      return;
    }
    if (m_overviewPinch) {
      Overview* overview = m_context.parts.overview.get();
      if (overview == nullptr || m_state != State::Overview) {
        m_overviewPinch = false;
        m_state = State::Idle;
        return;
      }
      // libinput reports a 4-finger swipe as a pinch when the fingers spread a little, so the hand's travel up counts
      // as well as the pinch in.
      const double travel =
          (m_pinchScale - event->scale) * kPinchDistancePx - (useOf(false) == GestureUse::Overview ? event->dy : 0.0);
      m_pinchScale = event->scale;
      // No sideways test: a pinch's centre drifts while the fingers close.
      overviewTravel(travel, 0.0, event->time_msec);
      return;
    }
    if (!m_clientPinch) {
      return;
    }
    wlr_pointer_gestures_v1_send_pinch_update(
        m_pointerGestures, m_context.above.seat->wlr(), event->time_msec, event->dx, event->dy, event->scale,
        event->rotation
    );
  }

  void Gestures::handlePinchEnd(void* data) {
    auto* event = static_cast<wlr_pointer_pinch_end_event*>(data);
    kLog.debug("pinch end cancelled {}, state {}", event->cancelled, static_cast<int>(m_state));
    m_context.requests.notifyIdleActivity();
    if (m_trackerPinch) {
      m_trackerPinch = false;
      m_context.model.protocols.dskSurfaces->endSwipe(event->time_msec);
      scheduleTrackerFrames();
      return;
    }
    const bool swiped = std::exchange(m_pinchSwipe, false);
    if (std::exchange(m_actionPinch, false) || swiped || m_state == State::PinchOrSwipe) {
      endSwipe(event->cancelled, event->time_msec);
      return;
    }
    if (m_overviewPinch) {
      m_overviewPinch = false;
      if (m_state == State::Overview) {
        finishOverview(event->cancelled, event->time_msec);
      }
      return;
    }
    if (!std::exchange(m_clientPinch, false) || m_context.model.session.locked()) {
      return;
    }
    wlr_pointer_gestures_v1_send_pinch_end(
        m_pointerGestures, m_context.above.seat->wlr(), event->time_msec, event->cancelled
    );
  }

  // ===== Hold handlers (forward unconditionally) =====

  void Gestures::handleHoldBegin(void* data) {
    m_context.above.cursor->flushMotion();
    auto* event = static_cast<wlr_pointer_hold_begin_event*>(data);
    m_context.requests.notifyInputActivity();
    m_context.requests.otherInputUsed();
    if (m_context.model.session.locked() || m_context.requests.desktopCovered()) {
      return;
    }
    // Resting fingers catch a running overview open or close, as on GNOME; a swipe that follows takes it from there.
    if (Overview* overview = m_context.parts.overview.get();
        overview != nullptr && event->fingers >= 3 && m_state == State::Idle && overview->zoomAnimating()) {
      static_cast<void>(overview->gestureGrab(&m_holdOverviewHeading, &m_holdCaughtOverview));
    }
    m_clientHold = true;
    wlr_pointer_gestures_v1_send_hold_begin(
        m_pointerGestures, m_context.above.seat->wlr(), event->time_msec, event->fingers
    );
  }

  void Gestures::handleHoldEnd(void* data) {
    auto* event = static_cast<wlr_pointer_hold_end_event*>(data);
    m_context.requests.notifyIdleActivity();
    // A swipe that starts now catches the motion again where it is.
    resumeCaughtOverview(m_holdCaughtOverview, m_holdOverviewHeading);
    if (!std::exchange(m_clientHold, false) || m_context.model.session.locked()) {
      return;
    }
    wlr_pointer_gestures_v1_send_hold_end(
        m_pointerGestures, m_context.above.seat->wlr(), event->time_msec, event->cancelled
    );
  }

} // namespace andromeda
