#pragma once

#include "config/config_types.h"
#include "render/animation/animation_manager.h"
#include "compositors/wayland_toplevels.h"
#include "core/timer_manager.h"
#include "render/scene/input_dispatcher.h"
#include "shell/list_reflow.h"
#include "shell/session/session_end_blockers.h"
#include "shell/session/session_end_phase.h"
#include "system/icon_resolver.h"
#include "wayland/layer_surface.h"
#include "protocols/async_file_writer.h"
#include "protocols/ipc_channel.h"


#include <array>
#include <functional>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class Button;
class CountdownRingNode;
class Flex;
class CompositorPlatform;
class ConfigService;
class Glyph;
class InputArea;
class IpcService;
class Label;
class Node;
class PeopleService;
class PowerConfigService;
class SessionActionRunner;
class SessionGuard;
class InhibitPortal;
class LogindService;
class RenderContext;
class Renderer;
class ScrollView;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;
struct wl_output;

// D3 power choices on the blurred desktop (.agent/DESIGN.md "Power menu and session end", mockup power-menu.html
// section 1): Lock / Sleep / Restart / Shut Down as 88 px round buttons, the focused one white. Arrows move, Enter
// picks, Esc or a click on the desktop closes. Holding the power key fills a ring for 2 s, then shuts down after a
// 0.5 s fade; a release cancels. Opens on Ctrl+Alt+Delete and a power-key tap (`noctalia msg power-overlay`).
//
// Restart, Shut Down and Log Out end the session in place (sections 2 and 3): every window is asked to close; when all
// close, an alert counts 60 s (paused while the pointer is on it) and then acts; apps still open after 5 s are listed,
// each with Show, or Force Quit once it does not respond, and the action goes on by itself once the list is empty. Show
// puts the sheet aside for that app: the center island keeps the waiting end in sight until its windows are gone.
class PowerOverlay {
public:
  // A session end that waits for open apps with its sheet aside.
  struct Waiting {
    std::string action;
    std::size_t apps = 0;
    bool operator==(const Waiting&) const = default;
  };
  [[nodiscard]] const std::optional<Waiting>& waiting() const noexcept { return m_waiting; }
  void setWaitingCallback(std::function<void()> callback) { m_waitingChanged = std::move(callback); }
  // Brings the sheet back.
  void resumeEnd();

  void initialize(
      WaylandConnection& wayland, RenderContext* renderContext, ConfigService* config, IpcService* ipc,
      CompositorPlatform* platform
  );
  void registerIpc(IpcService& ipc);
  // Takes logind's handle-power-key block, so the key comes to us (as gnome-settings-daemon does) and follows the
  // Settings › Power choice: the power menu (logind "poweroff"), Sleep, Hibernate, Lock or nothing.
  void setPowerKeyHandling(LogindService* logind, const PowerConfigService* power, std::function<bool()> locked);
  // Other users' sessions show in the session-end alert; the guard is watched while a session end runs.
  void setSessionGuard(SessionGuard* guard) { m_guard = guard; }
  // With somebody else still logged in (switch user), Restart and Shut Down ask first: they lose what they have open.
  void setPeople(PeopleService* people) { m_people = people; }
  // Apps that asked the Inhibit portal to delay logout join the blocker list with their reason; its monitors answer
  // Query End before any window is closed.
  void setInhibitPortal(InhibitPortal* portal);
  void onGuardChanged();
  // Runs the session-end action and reports its failure back, so the portal leaves Ending only for that run.
  void setSessionActionRunner(SessionActionRunner* runner) { m_runner = runner; }
  // "Reopen windows when you log back in" (D3): the apps open when the last session ended with it checked. Returns
  // them once, then forgets them.
  [[nodiscard]] static std::vector<std::string> takeReopenApps();
  void show(wl_output* output);
  void hide();
  // `action` is reboot, shutdown or logout. `authorized`: the question about other people is answered. `waited`: the
  // run of endAfterWait.
  void beginEnd(
      const std::string& action, bool authorized = false, std::optional<SessionPanelActionConfig> waited = std::nullopt
  );
  // The session end `run` waited for a system update, and the user may have gone on working: it starts anew, with the
  // windows and the countdown. Not when another end has started meanwhile.
  void endAfterWait(const SessionPanelActionConfig& run);
  // For a restart or shutdown from anywhere but this overlay (search, Settings, IPC): with somebody else logged in it
  // shows the question and returns true, and the caller drops its request.
  [[nodiscard]] bool holdForOthers(std::string_view action);
  // Switch user while `app` uses the microphone: `go` runs when the user goes on anyway.
  void askSwitch(std::string app, std::string name, std::function<void()> go);
  void onOutputChange();
  void onToplevelChange();
  [[nodiscard]] bool isActive() const noexcept { return m_surface != nullptr; }
  [[nodiscard]] bool onPointerEvent(const PointerEvent& event);
  [[nodiscard]] bool onKeyboardEvent(const KeyboardEvent& event);
  [[nodiscard]] bool ownsSurface(const wl_surface* surface) const noexcept;

private:
  struct Choice {
    InputArea* area = nullptr;
    Flex* circle = nullptr;
    Glyph* glyph = nullptr;
    Label* label = nullptr;
  };

  void prepareFrame(bool needsUpdate, bool needsLayout);
  void buildScene(float width, float height);
  void syncFocus();
  void pick(std::size_t index);
  void startHold();
  void cancelHold();
  void run(const char* action);
  void powerKeyDown();
  void powerKeyUp();
  enum class Mode : std::uint8_t { Choices, Others, Call, Closing, Countdown, Blockers, Ending };
  void setMode(Mode mode);
  // Drops the surface but keeps the session-end state, so windows behind it take input.
  void hideSurface();
  // Countdown and Blockers survive a lost surface: the sheet comes back. Without an output the countdown's action goes
  // on, and the blocker sheet waits for one: apps are still open.
  void onSurfaceLost();
  void restoreSheet();
  void startCountdown();
  // Names of the other people who are logged in.
  [[nodiscard]] std::vector<std::string> othersIn() const;
  void endForOthers();
  void goOnSwitch();
  void closeWindows();
  void buildChoices(Node& root, float scale);
  void buildOthers(Node& root, float scale);
  void buildCall(Node& root, float scale);
  void buildCountdown(Node& root, float scale);
  void buildBlockers(Node& root, float scale);
  // One app of the blocker sheet, as shown.
  struct BlockerRow {
    std::string key;
    std::string name;
    std::string detail;
    std::string icon;
    bool stuck = false;
    bool hasWindow = false;
    bool operator==(const BlockerRow&) const = default;
  };
  [[nodiscard]] std::vector<session_end::BlockingApp> blockingApps() const;
  [[nodiscard]] std::vector<BlockerRow> blockerRows();
  // Fills the sheet's list from the open apps when they changed. Inside a frame: icons load on its renderer.
  void syncBlockerList(Renderer& renderer);
  void layoutBlockers(Flex& card, Renderer& renderer, float room);
  void revealFocusedRow();
  // Before the scene of the sheet goes.
  void dropBlockerSheet();
  void showBlocker(const std::string& key);
  void forceQuitBlocker(const std::string& key);
  void syncWaiting();
  [[nodiscard]] std::vector<ToplevelInfo> openWindows() const;
  void checkWindows();
  void tickCountdown();
  void finishEnd();
  void runEnd(const SessionPanelActionConfig& run, std::uint64_t generation);
  [[nodiscard]] std::string endText(const char* kind) const;

  WaylandConnection* m_wayland = nullptr;
  RenderContext* m_renderContext = nullptr;
  ConfigService* m_config = nullptr;
  IpcService* m_ipc = nullptr;
  SessionActionRunner* m_runner = nullptr;
  session_end::Machine m_sessionEnd;
  CompositorPlatform* m_platform = nullptr;
  Mode m_mode = Mode::Choices;
  std::string m_endAction;
  // What runs at the end of an endAfterWait; otherwise m_endAction itself.
  std::optional<SessionPanelActionConfig> m_waited;
  PeopleService* m_people = nullptr;
  // The switch that waits for an answer (Mode::Call).
  struct PendingSwitch {
    std::string app;
    std::string name;
    std::function<void()> go;
  };
  PendingSwitch m_switch;
  // Agreed to in Mode::Others: no countdown after it.
  bool m_authorized = false;
  // The action that was agreed to and is on its way to the runner: holdForOthers lets it through once.
  std::string m_agreed;
  Timer m_queryTimer; // runs while Inhibit monitors answer Query End
  Timer m_closeTimer;
  Timer m_tickTimer;
  int m_secondsLeft = 0;
  bool m_countPaused = false;
  Label* m_countLabel = nullptr;
  Node* m_level = nullptr;
  // The windows that were open at the last check of a session end.
  std::vector<ToplevelInfo> m_blockers;
  wl_output* m_output = nullptr;
  std::unique_ptr<LayerSurface> m_surface;
  AnimationManager m_animations;
  InputDispatcher m_input;
  std::unique_ptr<Node> m_root;
  InputArea* m_backdrop = nullptr;
  Node* m_content = nullptr;
  Label* m_hint = nullptr;
  CountdownRingNode* m_ring = nullptr;
  std::array<Choice, 5> m_choices{};
  std::size_t m_focused = 0;
  bool m_pointerInside = false;
  bool m_holding = false;
  float m_holdProgress = 0.0F;
  AnimationManager::Id m_holdAnim = 0;
  // The fade after the ring fills; its end shuts down, so every mode change cancels it with the hold.
  AnimationManager::Id m_holdFade = 0;
  ipc::Fd m_powerKeyInhibit;
  std::shared_ptr<int> m_aliveToken = std::make_shared<int>(0);
  const PowerConfigService* m_power = nullptr;
  std::function<bool()> m_locked;
  // The choices were already open when this power-key press began: a tap closes them.
  bool m_openBeforePress = false;
  SessionGuard* m_guard = nullptr;
  InhibitPortal* m_portal = nullptr;
  // Logout inhibitors as of the last check: app id, reason.
  std::vector<std::pair<std::string, std::string>> m_appBlockers;
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> appBlockers() const;
  // Sets the portal from the mode and the session-end machine; called after every change of either.
  void syncPortal();
  bool m_guardWatched = false;
  bool m_reopen = true;
  std::vector<std::string> m_reopenApps;
  // Writes on the file writer; `done` runs on the main loop once the file landed (or failed).
  void saveReopen(const std::vector<std::string>& apps, andromeda::WriteDone done = {}) const;
  void watchGuard(bool on);

  std::optional<Waiting> m_waiting;
  std::function<void()> m_waitingChanged;
  // The app that Show put the sheet aside for; empty while the sheet shows or waits for a screen.
  std::string m_shownApp;
  // The blocker sheet: its list changes in place, so a scroll, the pointer and the focus stay where they are.
  std::vector<BlockerRow> m_blockerRows;
  bool m_blockersFilled = false;
  Label* m_blockerTitle = nullptr;
  Label* m_blockerBody = nullptr;
  ScrollView* m_blockerScroll = nullptr;
  Button* m_cancelButton = nullptr;
  ListReflow m_blockerReflow;
  // The list keeps the height it reached, so the buttons under it stay under the pointer while apps close.
  float m_blockerListHeight = 0.0F;
  IconResolver m_icons{true};
  // The next frame moves the card in.
  bool m_cardEnters = false;
};
