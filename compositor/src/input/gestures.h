#pragma once

#include "input/gesture_choice.h"
#include "input/gesture_physics.h"
#include "input/gesture_settings.h"
#include "input/swipe_tracker.h"
#include "util/tracked.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <wayland-server-core.h>

struct wlr_pointer_gestures_v1;
struct wlr_pointer;
struct wlr_pointer_pinch_begin_event;
struct wlr_pointer_pinch_update_event;
struct wlr_pointer_swipe_begin_event;

namespace andromeda {

  class Output;
  class Overview;
  struct PolicyContext;
  class Workspace;
  class WorkspaceGroup;

  class Gestures {
  public:
    Gestures(const PolicyContext& context, wlr_pointer_gestures_v1* pointerGestures);
    ~Gestures();

    Gestures(const Gestures&) = delete;
    Gestures& operator=(const Gestures&) = delete;

    void cancelForOutput(Output* output);
    // Settle every compositor-owned gesture before a layout change replaces the
    // objects and axes it captured. Client-forwarded gestures are left alone.
    void cancelForLayoutChange();
    // Sends a cancelled end for every gesture a client saw begin (swipe, pinch, hold) while its surface still has the
    // pointer. The session lock calls it before focus leaves: the handlers drop every later event while locked.
    void endClientGestures();
    // Ends an in-flight workspace swipe without settling its slide, for the overview to finish on the filmstrip.
    // `target` is where a release would land, the starting workspace when it would snap back; `offset` is the swipe's
    // position relative to it in rows. `group` is null when no swipe was in flight.
    struct SwitchPick {
      WorkspaceGroup* group = nullptr;
      Workspace* target = nullptr;
      double offset = 0;
      double velocity = 0; // rows/s
    };
    [[nodiscard]] SwitchPick pickSwitchForOverview();
    // Mouse-button bindings use the same overscroll, velocity projection, and
    // column settling as the three-finger strip gesture, but pointer travel is
    // mapped one-to-one to content travel. The point picks the strip: the active
    // workspace, or the overview row under it while the overview is up.
    [[nodiscard]] bool beginPointerScroll(double lx, double ly);
    void updatePointerScroll(double dx, double dy, uint32_t timeMsec);
    void endPointerScroll(bool cancelled, uint32_t timeMsec);
    // A gesture or pointer scroll is moving compositor content.
    [[nodiscard]] bool movingContent() const {
      return m_state != State::Idle
          && m_state != State::Forward
          && m_state != State::Pending
          && m_state != State::AppSwitch
          && m_state != State::Actions
          && m_state != State::PinchOrSwipe;
    }

  private:
    // Tracker: a dsk_tracker_v1 under the pointer owns the swipe. AppSwitch: the shell's window switcher follows a
    // 3-finger swipe across the workspace axis where the workspace has no strip. Actions: the gesture runs the actions
    // chosen for it. PinchOrSwipe: four fingers that libinput calls a pinch, before the travel says which it is.
    enum class State {
      Idle,
      Forward,
      Pending,
      Scroll,
      Switch,
      Overview,
      OverviewSelect,
      Tracker,
      AppSwitch,
      Actions,
      PinchOrSwipe
    };
    enum class ScrollSource { None, Swipe, Pointer, OverviewPointer };

    static void onSwipeBegin(wl_listener* listener, void* data);
    static void onSwipeUpdate(wl_listener* listener, void* data);
    static void onSwipeEnd(wl_listener* listener, void* data);
    static void onPinchBegin(wl_listener* listener, void* data);
    static void onPinchUpdate(wl_listener* listener, void* data);
    static void onPinchEnd(wl_listener* listener, void* data);
    static void onHoldBegin(wl_listener* listener, void* data);
    static void onHoldEnd(wl_listener* listener, void* data);

    void scheduleTrackerFrames() const;
    bool m_trackerPinch = false; // a dsk_tracker_v1 pinch tracker owns the running pinch
    // A client was sent a pinch or hold begin and is owed its end. Only these forward updates and ends, so a pinch the
    // compositor took (overview) never leaks its tail to a client that never saw it begin.
    bool m_clientPinch = false;
    bool m_clientHold = false;
    void handleSwipeBegin(void* data);
    void handleSwipeUpdate(void* data);
    void handleSwipeEnd(void* data);
    void handlePinchBegin(void* data);
    void handlePinchUpdate(void* data);
    void handlePinchEnd(void* data);
    void handleHoldBegin(void* data);
    void handleHoldEnd(void* data);

    void cancelActive();
    void finishScroll(bool cancelled, uint32_t timeMsec);
    void finishSwitch(bool cancelled, uint32_t timeMsec);
    // The window switcher opens one step toward the travel's sign once the travel passes a dead zone; false without a
    // shell.
    [[nodiscard]] bool beginAppSwitch(bool vertical, double travel);
    void updateAppSwitch(double travel);
    void finishAppSwitch(bool cancelled);
    // What a swipe of `m_fingers` does on either axis, on the output the pointer prefers.
    [[nodiscard]] GestureUse useOf(bool horizontal) const;
    // Takes a three- or four-finger swipe; false when neither axis has a use, so applications get it.
    [[nodiscard]] bool beginSwipe(const wlr_pointer_swipe_begin_event& event);
    void followSwipe(wlr_pointer* pointer, double dx, double dy, uint32_t timeMsec);
    void endSwipe(bool cancelled, uint32_t timeMsec);
    [[nodiscard]] GestureUse pinchOf() const;
    [[nodiscard]] bool beginPinch(const wlr_pointer_pinch_begin_event& event);
    void decidePinch(const wlr_pointer_pinch_update_event& event);
    // Fingers that land catch a running open or close where it is drawn (niri, GNOME).
    void catchOverview(uint32_t timeMsec);
    void beginOverviewSelect(wlr_pointer* pointer);
    void dropPending();
    void beginActions(const GestureSettings& gesture);
    // Travel toward the second action of the gesture is positive.
    void updateActions(double travel);
    void overviewTravel(double along, double across, uint32_t timeMsec);
    void finishOverview(bool cancelled, uint32_t timeMsec);
    [[nodiscard]] double overviewGestureProgress() const;
    void silentCancel();
    // Lets an overview open or close that resting fingers stopped go on to `heading`, once, unless something else
    // moved the overview since.
    void resumeCaughtOverview(bool& caught, int heading);
    [[nodiscard]] bool beginScroll(Workspace* workspace, double scale, ScrollSource source);
    void updateScroll(double delta, uint32_t timeMsec);
    // Travel along the workspace axis, in the pixels libinput reports for it.
    void updateSwitch(double travel, uint32_t timeMsec);
    // Where a released workspace switch lands, and what the slide keeps of its speed. The release uses it, and so does
    // the overview when it takes a swipe that is still in flight.
    [[nodiscard]] GesturePhysics::StepRelease switchSettle(uint32_t timeMsec);
    // A held mouse button owns the scroll state until it is released, whether it pans the active workspace or an
    // overview row. Touchpad gestures step aside for it.
    [[nodiscard]] bool pointerScrollActive() const {
      return m_state == State::Scroll
          && (m_scrollSource == ScrollSource::Pointer || m_scrollSource == ScrollSource::OverviewPointer);
    }

    const PolicyContext& m_context;
    wlr_pointer_gestures_v1* m_pointerGestures = nullptr;
    State m_state = State::Idle;
    double m_accumX = 0;
    double m_accumY = 0;
    Output* m_output = nullptr;
    int m_naturalScrollDirection = 1;

    // Scroll state (horizontal 3-finger).
    Ref<Workspace> m_scrollWorkspace; // null once it is gone
    double m_scrollStart = 0; // on screen when the gesture took the strip
    // Where the strip rested or was heading then; a cancel returns there.
    double m_scrollRest = 0;
    bool m_scrollRestCentered = false;
    double m_scrollLow = 0;
    double m_scrollHigh = 0;
    int m_viewportPrimary = 0;
    [[nodiscard]] double scrollOverscrollLimit() const {
      return GesturePhysics::kOverscrollLimit * std::max(1, m_viewportPrimary);
    }
    double m_scrollScale = 1.0;
    bool m_scrollVertical = false;
    ScrollSource m_scrollSource = ScrollSource::None;
    SwipeTracker m_scrollTracker;

    // AppSwitch state: travel across the workspace axis since the open or the last selection step.
    bool m_appSwitchVertical = false;
    bool m_appSwitchOpen = false;
    double m_appSwitchTravel = 0;

    // Switch state (vertical 3-finger).
    WorkspaceGroup* m_switchGroup = nullptr;
    SwipeTracker m_switchTracker;
    // Where the slide was, in steps from its base, when the gesture took it over: nonzero only when the gesture started
    // while a settle was still running.
    double m_switchStart = 0;
    // The steps this gesture can land on.
    int m_switchLow = 0;
    int m_switchHigh = 0;

    // The swipe being decided or followed.
    uint32_t m_fingers = 0;
    bool m_travelHorizontal = false; // the axis its travel locked to
    // Its overview axis caught the overview at the landing, before the axis was known.
    bool m_overviewLanded = false;
    bool m_overviewWasOpen = false; // when the fingers landed
    bool m_pinchSwipe = false;      // a swipe that arrives as pinch events

    // Actions state: copies, so a reload cannot change a gesture in flight.
    std::array<std::optional<Keybind>, 2> m_actions;
    ActionTravel m_actionTravel;
    // A 4-finger pinch that runs actions: its scale travel feeds m_actionTravel.
    bool m_actionPinch = false;

    // Overview state (vertical 4-finger): swipe up opens, swipe down closes.
    int m_overviewHeading = 0;
    bool m_overviewCaught = false;
    bool m_holdCaughtOverview = false;
    int m_holdOverviewHeading = 0;
    double m_overviewBase = 0.0; // the stop the 4-finger gesture began on: 0 closed, 1 open
    // A 4-finger pinch drives the overview: the scale it last reported, against the 1.0 it began at.
    bool m_overviewPinch = false;
    double m_pinchScale = 1.0;
    SwipeTracker m_overviewTracker;
    // A 4-finger gesture moves the overview only once its travel leaves the dead zone; until then the travel adds up here.
    bool m_overviewArmed = false;
    double m_deadAlong = 0.0;
    double m_deadAcross = 0.0;
    uint32_t m_overviewBeginMsec = 0;

    wl_listener m_swipeBegin{};
    wl_listener m_swipeUpdate{};
    wl_listener m_swipeEnd{};
    wl_listener m_pinchBegin{};
    wl_listener m_pinchUpdate{};
    wl_listener m_pinchEnd{};
    wl_listener m_holdBegin{};
    wl_listener m_holdEnd{};
  };

} // namespace andromeda
