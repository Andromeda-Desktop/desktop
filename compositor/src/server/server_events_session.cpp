#include "config/config.h"
#include "config/config_watcher.h"
#include "config/resolve.h"
#include "core/log.h"
#include "core/screen_activity_recorder.h"
#include "desktop-unstable-v1-protocol.h"
#include "input/agent_focus.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/hover_clicker.h"
#include "input/input_capture.h"
#include "input/keyboard.h"
#include "input/keyboard_leds.h"
#include "input/large_text_reader.h"
#include "input/seat.h"
#include "input/system_keymap.h"
#include "input/text_input.h"
#include "layer/layer_shell_permissions.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "lock/session_lock.h"
#include "output/display_store.h"
#include "output/identity.h"
#include "output/magnifier.h"
#include "output/mirror.h"
#include "output/output.h"
#include "overview/overview.h"
#include "protocols/async_file_writer.h"
#include "provider/provider.h"
#include "scene/effect_registry.h"
#include "scene/hint_rect.h"
#include "scene/quit_confirm.h"
#include "scene/screen_corners.h"
#include "server/allocator.h"
#include "server/apps_bus.h"
#include "server/area_scroller.h"
#include "server/backend_manager.h"
#include "server/desktop_output_manager.h"
#include "server/desktop_settings_manager.h"
#include "server/desktop_shell.h"
#include "server/global_shortcut_service.h"
#include "server/ipc.h"
#include "server/server.h"
#include "server/server_events_internal.h"
#include "server/sleep_watch.h"
#include "server/still_capture.h"
#include "view/popup.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {
    constexpr Logger kLog("server");
  } // namespace

  void Server::onNewLayerSurface(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newLayerSurface);
    auto surface = std::make_unique<LayerSurface>(*self, static_cast<wlr_layer_surface_v1*>(data));
    if (surface->layerSurface() == nullptr) {
      return;
    }
    auto* wlrLayer = static_cast<wlr_layer_surface_v1*>(data);
    if (const wlr_security_context_v1_state* context =
            self->clientSecurityContext(wl_resource_get_client(wlrLayer->resource))) {
      std::string app = std::format(
          "{}/{}", context->sandbox_engine != nullptr ? context->sandbox_engine : "",
          context->app_id != nullptr ? context->app_id : ""
      );
      const std::vector<std::string> ruleGlobals =
          securityContextRuleGlobals(config(), context->sandbox_engine, context->app_id);
      // A rule grant is config, not an answer: such surfaces carry no app, so a revoke leaves them alone.
      if (std::ranges::find(ruleGlobals, std::string_view("zwlr_layer_shell_v1")) == ruleGlobals.end()) {
        if (self->m_deniedLayerShellApps.contains(app)) {
          LayerSurface* denied = surface.get();
          self->m_layerSurfaces.push_back(std::move(surface));
          // Sends closed; destroy removes the surface again.
          wlr_layer_surface_v1_destroy(denied->layerSurface());
          return;
        }
        if (!self->m_allowedLayerShellApps.contains(app) && !self->m_layerShellPermissions->contains(app)) {
          surface->awaitAccess();
        }
        surface->setSandboxApp(std::move(app));
      }
    }
    if (wlrLayer->namespace_ != nullptr && currentLayerNamespace(wlrLayer->namespace_) == kWindowSwitcherNamespace) {
      // The shell's app switcher lives exactly as long as this surface: frozen apps thaw while it is open.
      struct ThawWatch {
        Server* server = nullptr;
        wl_listener destroy{};
      };
      auto* watch = new ThawWatch{.server = self, .destroy = {}};
      watch->destroy.notify = [](wl_listener* listener, void* /*data*/) {
        ThawWatch* owner;
        owner = wl_container_of(listener, owner, destroy);
        wl_list_remove(&owner->destroy.link);
        --owner->server->m_windowSwitchers;
        owner->server->holdQosThawIntent(false);
        delete owner;
      };
      wl_signal_add(&wlrLayer->events.destroy, &watch->destroy);
      ++self->m_windowSwitchers;
      self->holdQosThawIntent(true);
    }
    const bool awaiting = surface->awaitingAccess();
    self->m_layerSurfaces.push_back(std::move(surface));
    self->raiseStatusSurfaces();
    self->scheduleIpcLayersEvent();
    if (awaiting) {
      self->promptLayerShellAccess();
    }
  }

  void Server::onNewSessionLock(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newSessionLock);
    self->beginSessionLock(static_cast<wlr_session_lock_v1*>(data));
  }

  void Server::beginSessionLock(wlr_session_lock_v1* lock) {
    if (m_inputCapture != nullptr) {
      m_inputCapture->suspend();
    }
    if (std::holds_alternative<ConsentCapture>(m_consent)) {
      dismissConfirmation();
    }
    if (m_sessionLock != nullptr) {
      kLog.info("denying session lock; one is already active");
      wlr_session_lock_v1_destroy(lock);
      return;
    }

    // The lock screen's clock is glass in the shape of digits: its program links while the lock client starts drawing.
    fx_renderer_warm_glass_part(m_renderer, FX_GLASS_SHAPED);
    m_sessionLock = std::make_unique<SessionLock>(*this, lock);
    m_sessionLock->start();
    if (m_inputCapture != nullptr) {
      m_inputCapture->refreshBlocked();
    }
  }

  bool Server::lockPending() const {
    return m_sessionLock != nullptr && !m_sessionLock->unlocked() && !sessionLocked();
  }

  void Server::activateSessionLock(SessionLock* lock) {
    if (m_sessionLock.get() != lock) {
      return;
    }
    lockBehindBlank();
    if (m_activity == SessionActivity::RestartLocked) {
      applyActivity(SessionEvent::Lock);
      // A restart lock has no phase for a sleep: one that began in it goes on here, and its hold waits for this lock.
      if (m_sleepWatch != nullptr && m_sleepWatch->sleeping()) {
        applyActivity(SessionEvent::Sleep);
      }
    }
    if (m_desktopShell != nullptr) {
      m_desktopShell->sendRecovered();
    }
  }

  void Server::sleepReady() {
    if (m_sleepWatch != nullptr) {
      m_sleepWatch->ready();
    }
  }

  // The lock client's frames are presented (or their deadline passed); with no lock client, the blank lock has
  // just been raised: the hold is nearly spent or a restart locked the session, so it does not wait for a frame.
  void Server::readyForSleepIfLocked() {
    if (m_sleepWatch != nullptr && m_activity == SessionActivity::SleepingLocked
        && (m_sessionLock == nullptr || m_sessionLock->locked())) {
      m_sleepWatch->ready();
    }
  }

  void Server::noteOutputSettled() {
    if (m_sleepWatch != nullptr) {
      m_sleepWatch->outputSettled();
    }
  }

  // The sleep hooks run after user processes are frozen and may hold sleep while the CPU cools: the panels must not
  // show the frozen session meanwhile. Runs as the sleep hold ends and again at resume.
  void Server::darkenForSleep(bool dark) {
    for (const auto& output : m_outputs) {
      if (!output->setSleepDark(dark)) {
        kLog.warn("output '{}': cannot power {} for sleep", output->wlr()->name, dark ? "off" : "on");
      }
    }
  }

  // Follows both the end of the system's resume and the session's return to its VT, in either order: a card opened by
  // an inactive session takes no modeset, and its outputs would stay off. A stalled resume does not end by itself, so
  // when no screen of the primary card shows the session, each closed card that answers opens before the end.
  void Server::reopenSecondaryCards() {
    if (m_session == nullptr || !m_session->active || m_sleepWatch == nullptr) {
      return;
    }
    if (m_sleepWatch->systemAwake()) {
      m_backendManager->reopenSecondaryCards();
    } else if (m_sleepWatch->resumeStalled() && std::ranges::none_of(m_outputs, [](const auto& output) {
                 return output->desktopEnabled() && !output->lidDark();
               })) {
      m_backendManager->askSecondaryCards();
    }
  }

  void Server::lockBehindBlank() {
    if (m_lockFileManaged) {
      const std::string path = lockFilePath();
      // Holds the logind session ID: only a restart inside the same login stays locked.
      if (!writeFileReplacing(path, std::getenv("XDG_SESSION_ID") ?: "", 0666, 0700)) {
        kLog.error("cannot write the lock file {}: {}", path, std::strerror(errno));
      }
    }

    // A restart lock is behind the blank already. Only a lock client ends it, so its escape runs on without one.
    if (!locked(m_activity)) {
      applyActivity(SessionEvent::Lock);
    }

    updateLockBlank();
    setLockBlankEnabled(true);
    raiseLockTree();
  }

  // Every lock entry runs the same steps, so the restart lock cannot skip any.
  bool Server::applyActivity(SessionEvent event) {
    const SessionActivity from = m_activity;
    const std::optional<SessionActivity> to = nextActivity(from, event);
    if (!to) {
      kLog.error("invalid session transition {} on {}", static_cast<int>(event), static_cast<int>(from));
      return false;
    }
    const SessionActivity next = *to;
    if (next == from) {
      return true;
    }
    invalidateUtilityShortcut();
    // Before the lock surfaces show: a held still is above them.
    if (m_stillCapture != nullptr) {
      if (sleeping(next)) {
        m_stillCapture->sessionSleeping();
      } else if (locked(next)) {
        m_stillCapture->sessionLocked();
      }
    }
    m_sessionActivityEpoch.advance();
    if (m_restartLockEscape != nullptr) {
      wl_event_source_remove(m_restartLockEscape);
      m_restartLockEscape = nullptr;
    }
    // Before the lock takes focus, so a drag's release reaches the client that got the press.
    if (m_hoverClicker != nullptr && locked(from) != locked(next)) {
      m_hoverClicker->setLocked(locked(next));
    }
    if (!locked(from) && locked(next)) {
      if (m_agentFocus != nullptr) {
        m_agentFocus->leave(false);
      }
      if (m_provider != nullptr) {
        m_provider->setLocked(true);
      }
      // While the field still has the focus, so its preedit goes with the dictation.
      if (m_inputMethodRelay != nullptr) {
        m_inputMethodRelay->endDictation();
      }
      if (m_largeText != nullptr) {
        m_largeText->reset();
      }
      // Focus authority granted before lock may never become current on unlock.
      m_activationLockEpoch.advance();
      m_lockFocusOutput.clear();
      if (View* focused = View::fromSurface(m_seat->wlr()->keyboard_state.focused_surface)) {
        if (Workspace* workspace = focused->workspace(); workspace != nullptr && workspace->group() != nullptr) {
          if (const Output* output = workspace->group()->output(); output != nullptr) {
            m_lockFocusOutput = output->wlr()->name;
          }
        }
      }

      // A lock is no answer: the app asks again after unlock.
      m_pendingLayerShellApp.reset();
      dismissConfirmation();
      if (m_inputCapture != nullptr) {
        m_inputCapture->suspend();
      }
      if (m_eisInput != nullptr) {
        m_eisInput->setSessionLocked(true);
      }
      if (m_desktopShell != nullptr) {
        m_desktopShell->releaseKeys();
        m_desktopShell->areaScroller().end();
      }
      m_activity = next;
      dismissSnapChrome();
      m_effects.setSuspended(true);
      m_effects.applyOutputEffects();
      cancelModifierTap();
      // A running swipe ends now: the gesture handlers only settle it at its next event. A client's swipe, pinch or
      // hold gets its end while its surface still has the pointer; the handlers drop every later event.
      m_gestures->endClientGestures();
      m_gestures->cancelForLayoutChange();
      m_overview->forceClose();
      if (m_quitConfirm != nullptr) {
        m_quitConfirm->hide();
      }
      m_cursor->resetMode();
      m_cursor->clearConstraint();
      clearNormalFocus();
      // After the focus is gone: per-window layouts remember the window's own.
      usePasswordLayout();
      updateIdleInhibit();
      scheduleSuspensionSync();
    } else {
      m_activity = next;
      if (locked(from) && !locked(next)) {
        m_activationLockEpoch.advance();
        leaveLock();
        promptLayerShellAccess();
      }
    }
    if (m_screenActivity != nullptr) {
      m_screenActivity->setActivity(next);
    }
    if (m_appsBus != nullptr) {
      m_appsBus->setActivity(activityName(next));
    }
    updateGame();
    if (m_inputCapture != nullptr) {
      m_inputCapture->refreshBlocked();
    }
    readyForSleepIfLocked();
    if (next == SessionActivity::RestartLocked) {
      m_restartLockEscape = wl_event_loop_add_timer(
          wl_display_get_event_loop(m_display),
          [](void* data) {
            auto* server = static_cast<Server*>(data);
            kLog.error("no lock client in time after a restart; ending the session");
            // The session ends here, so the next login starts unlocked at the greeter.
            unlink(lockFilePath().c_str());
            server->requestSessionExit();
            return 0;
          },
          this
      );
      // ANDROMEDA_LOCK_ESCAPE_MS shortens the 10 s for the harness check.
      const char* escape = std::getenv("ANDROMEDA_LOCK_ESCAPE_MS");
      wl_event_source_timer_update(m_restartLockEscape, escape != nullptr ? std::atoi(escape) : 10000);
    }
    // Running window captures show black while locked and resume on unlock (output captures: redactedCaptureFrame).
    if (locked(from) != locked(next)) {
      for (const auto& view : m_registry.all()) {
        if (view != nullptr) {
          view->refreshCaptureHidden();
        }
      }
    }
    // Lock ends held global shortcuts; unlock shows an approval that waited.
    if (m_globalShortcutService != nullptr && locked(from) != locked(next)) {
      if (sessionLocked()) {
        m_globalShortcutService->suspend();
      } else {
        m_globalShortcutService->scheduleRefresh();
      }
    }
    return true;
  }

  void Server::unlockSession() { applyActivity(SessionEvent::Unlock); }

  void Server::leaveLock() {
    if (m_lockFileManaged) {
      unlink(lockFilePath().c_str());
    }
    if (m_eisInput != nullptr) {
      m_eisInput->setSessionLocked(false);
    }
    if (m_provider != nullptr) {
      m_provider->setLocked(false);
    }
    m_effects.setSuspended(false);
    m_effects.applyOutputEffects();
    for (const auto& output : m_outputs) {
      if (output->effectEligible() > 0) {
        output->scheduleEffectFrame();
      }
    }
    updateIdleInhibit();
    scheduleSuspensionSync();
    setLockBlankEnabled(false);
    // Before the focus returns, so the window gets its layout with it.
    if (!m_layoutBeforeLock.empty()) {
      setKeyboardLayout(std::exchange(m_layoutBeforeLock, {}));
    }
    // The cursor need not sit on the output that had focus, so restore the
    // remembered one. refocus() then keeps that output's active workspace, which
    // is what makes unlocking on an empty workspace stay there.
    Output* output = m_lockFocusOutput.empty() ? nullptr : outputFromName(m_lockFocusOutput);
    m_lockFocusOutput.clear();
    if (View* requested = m_focus.takeUnlockFocus(); requested != nullptr) {
      focusView(requested, FocusReason::ForeignActivation);
      if (seatFocusedWindow(*this) != nullptr) {
        return;
      }
    }
    refocus(output);
  }

  void Server::removeSessionLock(SessionLock* lock) {
    if (m_sessionLock.get() != lock) {
      return;
    }
    const bool abandoned = !lock->unlocked();
    m_sessionLock.reset();
    // A lock client that dies before its surfaces show leaves the lock request standing: lock behind the blank.
    if (abandoned && !sessionLocked()) {
      lockBehindBlank();
    }
    if (m_inputCapture != nullptr) {
      m_inputCapture->refreshBlocked();
    }
    if (!sessionLocked()) {
      wlr_scene_node_set_enabled(&m_lockTree->node, false);
    } else if (m_desktopShell != nullptr) {
      m_desktopShell->sendRelock();
    }
  }

  void Server::setLockBlankEnabled(bool enabled) {
    wlr_scene_node_set_enabled(&m_lockTree->node, enabled);
    wlr_scene_node_set_enabled(&m_lockBlank->node, enabled);
    if (enabled) {
      raiseLockTree();
    }
  }

  // Security boundary: never defer this through Dirty. One stale frame can
  // expose content that the lock exists to hide.
  void Server::updateLockBlank() {
    wlr_box layoutBox{};
    wlr_output_layout_get_box(m_outputLayout, nullptr, &layoutBox);
    if (layoutBox.width <= 0 || layoutBox.height <= 0) {
      return;
    }
    auto color = config().colors.backdrop;
    color[3] = 1.0F;
    wlr_scene_rect_set_color(m_lockBlank, color.data());
    wlr_scene_rect_set_size(m_lockBlank, layoutBox.width, layoutBox.height);
    wlr_scene_node_set_position(&m_lockBlank->node, layoutBox.x, layoutBox.y);
  }

  void Server::updateBackdrop() {
    wlr_box layoutBox{};
    wlr_output_layout_get_box(m_outputLayout, nullptr, &layoutBox);
    if (layoutBox.width <= 0 || layoutBox.height <= 0) {
      return;
    }
    wlr_scene_set_background_color(m_scene, config().colors.backdrop.data());
    wlr_scene_rect_set_color(m_backdrop, config().colors.backdrop.data());
    wlr_scene_rect_set_size(m_backdrop, layoutBox.width, layoutBox.height);
    wlr_scene_node_set_position(&m_backdrop->node, layoutBox.x, layoutBox.y);
    const AppliedBackdrop applied{config().colors.backdrop, layoutBox.x, layoutBox.y, layoutBox.width, layoutBox.height};
    if (m_appliedBackdrop == applied) {
      return;
    }
    m_appliedBackdrop = applied;
  }

  void Server::raiseLockTree() {
    wlr_scene_node_raise_to_top(&m_lockTree->node);
    raiseScreenCorners();
  }

  void Server::raiseScreenCorners() {
    if (m_screenCornersTree != nullptr) {
      wlr_scene_node_raise_to_top(&m_screenCornersTree->node);
    }
    if (m_stillTree != nullptr) {
      wlr_scene_node_raise_to_top(&m_stillTree->node);
    }
  }

  void Server::syncScreenCorners() {
    if (m_screenCorners != nullptr) {
      m_screenCorners->sync();
    }
  }

  void Server::onLayerKeyboardFocusChange(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_layerKeyboardFocusChange);
    self->invalidateUtilityShortcut();
    self->scheduleIpcLayersEvent();
  }

  void Server::closeLayerSurfaces(wlr_output* output) {
    std::vector<wlr_layer_surface_v1*> toClose;
    for (const auto& ls : m_layerSurfaces) {
      if (ls->layerSurface() != nullptr && ls->layerSurface()->output == output) {
        toClose.push_back(ls->layerSurface());
      }
    }
    for (wlr_layer_surface_v1* ls : toClose) {
      wlr_layer_surface_v1_destroy(ls);
    }
  }

  void Server::removeLayerSurface(LayerSurface* layerSurface, wlr_output* output) {
    std::erase_if(m_layerSurfaces, [layerSurface](const std::unique_ptr<LayerSurface>& entry) {
      return entry.get() == layerSurface;
    });
    arrangeLayers(output);
    scheduleIpcLayersEvent();
  }

} // namespace andromeda
