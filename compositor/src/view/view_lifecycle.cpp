#include "config/config.h"
#include "config/resolve.h"
#include "core/log.h"
#include "core/tracy.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "input/toplevel_drag.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/effect_registry.h"
#include "scene/fps_overlay.h"
#include "scene/ssd_frame.h"
#include "scene/surface_blur.h"
#include "scene/update_batch.h"
#include "server/background_effect.h"
#include "server/dsk_surface.h"
#include "server/greeter_mode.h"
#include "server/ipc.h"
#include "server/server.h"
#include "view/border_ring.h"
#include "view/game_identity.h"
#include "view/view.h"
extern "C" {
#include <andromedafx/render/effect.h>
}
#include "view/size_hints.h"
#include "view/snap_flyout.h"
#include "view/view_internal.h"
// clang-format off
#include <algorithm>
#include <cmath>
#include <utility>
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

namespace andromeda {
  namespace {

    // Greeter mode: one greeter window per output, so a new window takes the first output that shows none.
    Output* greeterOutputFor(Server& server, const View* opening) {
      for (const auto& output : server.outputs()) {
        const bool taken = std::ranges::any_of(server.views(), [&](const std::unique_ptr<View>& view) {
          return view.get() != opening
              && view->mapped()
              && view->workspace() != nullptr
              && view->workspace()->group() != nullptr
              && view->workspace()->group()->output() == output.get();
        });
        if (!taken && output->workspaceGroup() != nullptr) {
          return output.get();
        }
      }
      return server.outputFromWlr(server.preferredOutput());
    }
    constexpr Logger kLog("view");

    uint64_t monotonicNs() {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      return static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(now.tv_nsec);
    }

    // Distance the built-in windows_in "slide" style starts an opener below its resting position.
    constexpr int kOpenSlidePx = 60;

    constexpr int contentTypePriority(ContentType type) {
      switch (type) {
      case ContentType::Game:
        return 3;
      case ContentType::Video:
        return 2;
      case ContentType::Photo:
        return 1;
      case ContentType::None:
        return 0;
      }
      return 0;
    }

    View* tiledViewAtLayoutPoint(Workspace& workspace, double lx, double ly) {
      for (const Column& column : workspace.layout().columns()) {
        for (View* candidate : column.views) {
          if (candidate == nullptr || !candidate->mapped() || !candidate->tiled()) {
            continue;
          }
          const wlr_box target = workspace.presentedTiledBox(candidate);
          if (target.width > 0 && target.height > 0 && wlr_box_contains_point(&target, lx, ly)) {
            return candidate;
          }
        }
      }
      return nullptr;
    }
  } // namespace

  using view_detail::removeListener;
  using view_detail::toplevelSurfaceTreeNode;
  using view_detail::windowRuleWorkspace;
  using view_detail::windowRuleWorkspaceGroup;

  void View::watchViewSurfaceTree(wlr_surface* root, wlr_subsurface* attachment) {
    if (root == nullptr) {
      return;
    }
    watchViewSurface(root, attachment);

    wlr_subsurface* child;
    wl_list_for_each(child, &root->current.subsurfaces_below, current.link) {
      watchViewSurfaceTree(child->surface, child);
    }
    wl_list_for_each(child, &root->current.subsurfaces_above, current.link) {
      watchViewSurfaceTree(child->surface, child);
    }
  }

  void View::watchViewSurface(wlr_surface* surface, wlr_subsurface* attachment) {
    if (surface == nullptr) {
      return;
    }

    const auto existing =
        std::ranges::find_if(m_viewSurfaceWatches, [surface](const auto& watch) { return watch->surface == surface; });
    if (existing != m_viewSurfaceWatches.end()) {
      ViewSurfaceWatch& watch = **existing;
      if (watch.subsurface == nullptr && attachment != nullptr) {
        watch.subsurface = attachment;
        watch.subsurfaceDestroy.notify = onViewSubsurfaceDestroy;
        wl_signal_add(&attachment->events.destroy, &watch.subsurfaceDestroy);
      }
      return;
    }

    auto watch = std::make_unique<ViewSurfaceWatch>();
    watch->view = this;
    watch->surface = surface;
    watch->subsurface = attachment;
    watch->contentType = m_server->surfaceContentType(surface);
    watch->commit.notify = onViewSurfaceCommit;
    wl_signal_add(&surface->events.commit, &watch->commit);
    watch->newSubsurface.notify = onViewSurfaceNewSubsurface;
    wl_signal_add(&surface->events.new_subsurface, &watch->newSubsurface);
    // A secure subsurface that maps after its secure commit, or shows again, hides the window capture only here.
    watch->map.notify = onViewSurfaceMap;
    wl_signal_add(&surface->events.map, &watch->map);
    watch->unmap.notify = onViewSurfaceUnmap;
    wl_signal_add(&surface->events.unmap, &watch->unmap);
    if (watch->subsurface != nullptr) {
      watch->subsurfaceDestroy.notify = onViewSubsurfaceDestroy;
      wl_signal_add(&watch->subsurface->events.destroy, &watch->subsurfaceDestroy);
    }
    watch->destroy.notify = onViewSurfaceDestroy;
    wl_signal_add(&surface->events.destroy, &watch->destroy);
    m_viewSurfaceWatches.push_back(std::move(watch));
  }

  uint64_t View::clientFrames(const wlr_surface* surface) const {
    const auto watch =
        std::ranges::find_if(m_viewSurfaceWatches, [surface](const auto& candidate) { return candidate->surface == surface; });
    return watch != m_viewSurfaceWatches.end() ? (*watch)->frames : 0;
  }

  const FrameTimes* View::frameTimes() const {
    const uint64_t now = monotonicNs();
    const FrameTimes* best = nullptr;
    double most = -1.0;
    for (const auto& watch : m_viewSurfaceWatches) {
      if (watch->times == nullptr) {
        continue;
      }
      if (const double rate = watch->times->rates(now).now; rate > most) {
        most = rate;
        best = watch->times.get();
      }
    }
    return best;
  }

  // Every surface that draws is paced on its own: a game under Wine draws in a subsurface of its window.
  void View::paceFrame(ViewSurfaceWatch& watch) {
    const double limit = frameLimit();
    const bool counted = resolvedRules().showFps.value_or(false);
    const bool timed = limit > 0.0 || counted || game();
    if (!timed) {
      watch.times.reset();
      watch.limit.reset();
      m_fpsBadge.reset();
      return;
    }
    const uint64_t now = monotonicNs();
    if (watch.times == nullptr) {
      watch.times = std::make_unique<FrameTimes>();
    }
    watch.times->add(now);
    if (counted || m_fpsBadge != nullptr) {
      syncFpsBadge();
    }
    if (limit <= 0.0) {
      watch.limit.reset();
      return;
    }
    if (watch.limit == nullptr || watch.limit->framesPerSecond() != limit) {
      watch.limit.reset();
      watch.limit = std::make_unique<FrameLimit>(
          wl_display_get_event_loop(m_server->display()), watch.surface, limit,
          [this] { return m_presence.presence == Presence::Shown; }
      );
    }
    const Output* output = currentOutput();
    watch.limit->frame(now, output != nullptr ? output->paceDisplay() : FramePace::Display{});
  }

  void View::syncFpsBadge() {
    if (!resolvedRules().showFps.value_or(false)) {
      m_fpsBadge.reset();
      return;
    }
    const uint64_t now = monotonicNs();
    // Every surface's rate is worked out to find the game's, so only when the number is due.
    if (m_fpsBadge != nullptr && !m_fpsBadge->due(now)) {
      return;
    }
    const FrameTimes* times = frameTimes();
    if (times == nullptr || m_sceneTree == nullptr) {
      return;
    }
    if (m_fpsBadge == nullptr) {
      m_fpsBadge = std::make_unique<FpsBadge>(wl_display_get_event_loop(m_server->display()), m_sceneTree);
    }
    const Output* output = currentOutput();
    m_fpsBadge->show(now, *times, output != nullptr ? output->wlr() : nullptr);
  }

  void View::clearViewSurfaceWatches() {
    m_fpsBadge.reset();
    for (const auto& watch : m_viewSurfaceWatches) {
      wl_list_remove(&watch->commit.link);
      wl_list_remove(&watch->newSubsurface.link);
      wl_list_remove(&watch->map.link);
      wl_list_remove(&watch->unmap.link);
      if (watch->subsurface != nullptr) {
        wl_list_remove(&watch->subsurfaceDestroy.link);
      }
      wl_list_remove(&watch->destroy.link);
    }
    m_viewSurfaceWatches.clear();
  }

  void View::onMap(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_map);
    self->handleMap();
  }

  void View::onUnmap(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_unmap);
    self->handleUnmap();
  }

  void View::onRootSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_rootSurfaceDestroy);
    wl_list_remove(&self->m_rootSurfaceDestroy.link);
    self->m_rootSurfaceDestroy.link.next = nullptr;
    self->m_rootSurfaceDestroy.link.prev = nullptr;
  }

  void View::onCommit(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_commit);
    self->setNotResponding(false); // a hung client does not commit
    self->handleCommit();
    if (self->m_captureBlank != nullptr && self->m_captureBlank->node.enabled) {
      // The blank follows the window's size; map, unmap and the secure handler change what it hides.
      self->sizeCaptureBlank();
    }
        self->transitionConfigure(ConfigureEvent::Commit);
    if (self->m_presence.presence != Presence::Shown) {
      self->m_server->armBackgroundFrameTimer();
    }
    if (Ipc* ipc = self->m_server->ipc()) {
      ipc->notifyViewCommitted();
    }
  }

  void View::onViewSurfaceCommit(wl_listener* listener, void* /*data*/) {
    ViewSurfaceWatch* watch;
    watch = wl_container_of(listener, watch, commit);
    if ((watch->surface->current.committed & WLR_SURFACE_STATE_BUFFER) != 0) {
      ++watch->frames;
      watch->view->paceFrame(*watch);
    }
    watch->view->syncContentType(watch->surface);
    // Runs after the scene's own commit handler, which registered first when the scene tree took the subsurface.
    if (watch->subsurface != nullptr) {
      watch->view->refreshSubsurfaceCrop();
    }
  }

  void View::onViewSurfaceMap(wl_listener* listener, void* /*data*/) {
    ViewSurfaceWatch* watch;
    watch = wl_container_of(listener, watch, map);
    // The corner walk skips hidden surfaces, so the next commit of the window rounds this one.
    watch->view->m_commitLook.forget();
    watch->view->refreshCaptureHidden();
  }

  void View::onViewSurfaceUnmap(wl_listener* listener, void* /*data*/) {
    ViewSurfaceWatch* watch;
    watch = wl_container_of(listener, watch, unmap);
    watch->view->m_commitLook.forget();
    watch->view->refreshCaptureHidden();
  }

  void View::onViewSurfaceNewSubsurface(wl_listener* listener, void* data) {
    ViewSurfaceWatch* watch;
    watch = wl_container_of(listener, watch, newSubsurface);
    watch->view->m_commitLook.forget();
    auto* subsurface = static_cast<wlr_subsurface*>(data);
    watch->view->watchViewSurfaceTree(subsurface->surface, subsurface);
    watch->view->syncContentType();
  }

  void View::onViewSubsurfaceDestroy(wl_listener* listener, void* /*data*/) {
    ViewSurfaceWatch* watch;
    watch = wl_container_of(listener, watch, subsurfaceDestroy);
    watch->subsurface = nullptr;
    wl_list_remove(&watch->subsurfaceDestroy.link);
    watch->view->syncContentType();
  }

  void View::onViewSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    ViewSurfaceWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    View* view = watch->view;
    wl_list_remove(&watch->commit.link);
    wl_list_remove(&watch->newSubsurface.link);
    wl_list_remove(&watch->map.link);
    wl_list_remove(&watch->unmap.link);
    if (watch->subsurface != nullptr) {
      wl_list_remove(&watch->subsurfaceDestroy.link);
    }
    wl_list_remove(&watch->destroy.link);
    if (watch->limit != nullptr) {
      watch->limit->surfaceDestroyed();
    }
    std::erase_if(view->m_viewSurfaceWatches, [watch](const auto& candidate) { return candidate.get() == watch; });
  }

  void View::onDestroy(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_destroy);
    self->roleDestroyed();
  }

  void View::applyOpeningRestore(ResolvedWindowRule& rule, OpeningRestorePhase phase) {
    const auto consume = openingRestoreConsumption(m_guardedOpening, phase);
    if (consume.has_value()) {
      m_server->applyRestorePlacement(appId() != nullptr ? appId() : "", rule, *consume);
      m_server->applyXdgSessionPlacement(m_toplevel, rule, *consume);
    }
  }

  void View::handleMap() {
    const bool firstMap = !m_hasEverMapped;
    const bool guardedOpening = firstMap && m_guardedOpening;
    auto receipt = std::exchange(m_launchReceipt, std::nullopt);
    if (firstMap) {
      m_launchIconBox = m_server->endLaunchBusy(m_launchBusyToken, appId() != nullptr ? appId() : "?");
      m_launchBusyToken.reset();
    }
    m_hasEverMapped = true;
    // The XDG map signal is emitted before the root surface commit signal.
    // Refresh only the root cache here, then let each descendant's own commit
    // keep its cached double-buffered state authoritative.
    syncContentType(rootSurface());
    if (m_xsurface != nullptr) {
      if ((appId() != nullptr && isGameLauncher(appId())) || game()) {
        m_server->xwayland()->noteGameWindow();
      }
      if (m_server->xwayland()->gamesOnly()) {
        const wlr_box screen = m_server->xwayland()->outputs().regionAtX(m_xsurface->x, m_xsurface->y).x;
        m_xCoversOutput = m_xsurface->width == screen.width && m_xsurface->height == screen.height;
      }
      // X11 has no initial-commit handshake: send the opening configure now. The first buffer is presented through
      // committedContentBox() until the client redraws at the configured size.
      handleCommit(true);
    }
    transitionLifecycle(LifecycleEvent::Map);
    m_effects.resetSlots();
    m_openingFloatingSize.reset();
    m_presentedTiledBox = {};
    m_acceptClientMaximizeRequests = honorsRestoredMaximize();
    // Firefox often re-assert session maximize after map. With honor off, consume that one request so
    // it cannot override alone/default opening policy; later maximize requests stay valid.
    if (honorsRestoredMaximize()) {
      m_consumeRestoredMaximizeRequest = false;
    } else if (requestedMaximized()) {
      m_consumeRestoredMaximizeRequest = true;
    }
    m_acceptClientMaximizeIdle =
        wl_event_loop_add_idle(wl_display_get_event_loop(m_server->display()), onAcceptClientMaximizeRequests, this);
    if (m_acceptClientMaximizeIdle == nullptr) {
      kLog.error("failed to register opening maximize idle source");
      m_acceptClientMaximizeRequests = true;
    }
    m_server->cursor()->windowOpened(*this);
    m_server->scheduleIpcWindowsEvent();
    // The workspace listing counts mapped windows.
    m_server->scheduleIpcWorkspacesEvent();
    transitionPlacement({.event = PlacementEvent::Map, .flag = looksTiled()});
    const wlr_box& mapGeo = geometryBox();
    m_presentation.setSize(mapGeo.width, mapGeo.height);
    resetSurfaceClip();

    // Resolve opening rules before startup focus and placement can change
    // state-based matches. Dynamic rules use the live state later.
    m_initialRuleState = ruleState();
    m_initialRuleState.focused = false;
    m_initialRuleState.alone = false;
    ResolvedWindowRule rule = resolveWindowRules(
        config(), ruleText(appId()), ruleText(title()), m_xdgTag, m_contentType, m_initialRuleState,
        m_server->uptimeMs()
    );
    applyOpeningRestore(rule, OpeningRestorePhase::Map);
    m_initialRules = rule;
    m_initialRuleHistory.clear();
    m_initialRuleHistory.push_back(rule);
    m_initialRulesAppId = ruleText(appId());
    m_initialRulesTitle = ruleText(title());
    m_initialRulesXdgTag = m_xdgTag;
    m_initialRulesContentType = m_contentType;
    m_namedScrollingColumnName = rule.defaultScrollingColumn;
    m_namedScrollingColumnOrder = rule.defaultScrollingColumnOrder;
    m_ruleColumnDisplay = rule.defaultColumnDisplay;
    const bool launchRuleOverride = m_launchPlacementPending
        && (rule.defaultOutput.has_value() || rule.defaultWorkspace.has_value() || rule.defaultScratchpad.has_value());
    if (guardedOpening) {
      const auto sessionTicket = m_server->sessionActivityTicket();
      const auto* destination = m_launchWorkspace != nullptr ? m_launchWorkspace->workspace : nullptr;
      const bool hasFullscreen = destination != nullptr
          && std::ranges::any_of(destination->allViews(), [this](const View* other) {
               return other != this && other->layoutFullscreen();
             });
      if (!receipt || !receipt->receipt.validOrigin(FirstMapReceipt::Clock::now(), sessionTicket)
          || !m_launchPlacementPending || destination == nullptr || launchRuleOverride
          || openingParented() || requestedFullscreen() || scheduledFullscreen()
          || rule.defaultPinned.value_or(false) || rule.defaultFullscreen.value_or(false)
          || destination->floatingLayerRaised() || hasFullscreen) {
        // A rejected holding root must not run opening-rule side effects
        // (scratchpad summon, fullscreen changes or normal startup focus).
        // The client closes this suppressed root after the terminal refusal.
        clearLaunchPlacement(true, true);
        setOnActiveWorkspace(false);
        if (receipt) {
          if (const auto reply = receipt->reply.lock()) reply->publish(false, sessionTicket);
        }
        return;
      }
    }
    if (rule.defaultFloating) {
      transitionPlacement({.event = PlacementEvent::Map, .flag = !*rule.defaultFloating});
    }
    const bool restoreTiled = tiled();
    const bool draggedToplevel = m_server->seat()->toplevelDrags().attached(m_toplevel);
    // A passive utility belongs at its client's position over its parent, whatever app-wide rule tiles the client.
    if (draggedToplevel || passiveXwaylandUtility()) {
      transitionPlacement({.event = PlacementEvent::Map});
    }
    // Unsettled when any rule uses a title pattern: the first handleSetTitle after map re-applies disruptive effects
    // with the real title, even if the client mapped with a placeholder.
    m_initialTitleRulesSettled = !anyWindowRuleHasTitlePattern(config());
    m_initialContentTypeRulesSettled = m_contentType != ContentType::None
        || std::ranges::none_of(config().windowRules,
                                [](const WindowRule& candidate) { return candidate.matchContentType.has_value(); });

    showDecorations(!scheduledFullscreen());

    // A modal dialog attaches before it is placed anywhere: its parent's placement is its own, so none of the
    // placement rules below apply to it.
    reconcileAttachment();
    const bool placed = !attached();
    if (placed) {
      Workspace* launchWorkspace = m_launchWorkspace != nullptr ? m_launchWorkspace->workspace : nullptr;
      if (!launchRuleOverride
          && m_workspace == nullptr
          && launchWorkspace != nullptr
          && requestedFullscreenOutput() == nullptr) {
        setWorkspace(launchWorkspace, false, LayoutAttachOrigin::OpeningView);
      } else if (launchRuleOverride && m_workspace != nullptr) {
        setWorkspace(nullptr, false);
      }
      if (m_workspace != nullptr) {
        if (!rule.defaultScratchpad) {
          registerOpeningAloneColumn();
        }
        m_workspace->layoutAttach(
            this, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx, LayoutAttachOrigin::OpeningView
        );
      } else if (!attachToAvailableWorkspace(rule, LayoutAttachOrigin::OpeningView)) {
        setOnActiveWorkspace(true);
      }
    }
    bool assignedScratchpad = false;
    if (placed && rule.defaultScratchpad) {
      if (ScratchpadManager* scratchpad = m_server->scratchpadManager();
          scratchpad != nullptr && scratchpad->hasScratchpad(*rule.defaultScratchpad)) {
        Workspace* restoreWorkspace = m_workspace;
        Output* restoreOutput = restoreWorkspace != nullptr && restoreWorkspace->group() != nullptr
            ? restoreWorkspace->group()->output()
            : currentOutput();
        assignedScratchpad = scratchpad->assignAutomatic(
            this, *rule.defaultScratchpad, restoreOutput,
            ScratchpadManager::AutomaticAdmission{
                .restoreOutput = restoreOutput,
                .restoreWorkspace = restoreWorkspace,
                .focusOrigin = restoreOutput,
                .restoreTiled = restoreTiled,
                .updateRestoreLocation = true,
            }
        );
        if (assignedScratchpad && rule.defaultFocused.value_or(false)) {
          scratchpad->summon(*rule.defaultScratchpad, restoreOutput, this);
        }
      }
    }
    if (placed && !assignedScratchpad) {
      assignedScratchpad = inheritScratchpadFromParent(restoreTiled);
    }
    bool assignedLaunchScratchpad = false;
    if (placed
        && !assignedScratchpad
        && m_launchPlacementPending
        && !launchRuleOverride
        && !m_launchScratchpad.empty()
        && !rule.defaultPinned.value_or(false)) {
      if (ScratchpadManager* scratchpad = m_server->scratchpadManager()) {
        Workspace* restoreWorkspace = m_workspace;
        Output* restoreOutput = restoreWorkspace != nullptr && restoreWorkspace->group() != nullptr
            ? restoreWorkspace->group()->output()
            : currentOutput();
        assignedLaunchScratchpad = scratchpad->assignAutomatic(
            this, m_launchScratchpad, restoreOutput,
            ScratchpadManager::AutomaticAdmission{
                .restoreOutput = restoreOutput,
                .restoreWorkspace = restoreWorkspace,
                .focusOrigin = restoreOutput,
                .restoreTiled = restoreTiled,
                .updateRestoreLocation = true,
            }
        );
        assignedScratchpad = assignedLaunchScratchpad;
      }
    }
    if (placed && !assignedScratchpad && rule.defaultPinned && *rule.defaultPinned) {
      setPinned(true, false);
    }
    if (assignedScratchpad) {
      // Scratchpad admission has detached the view from its workspace, so its
      // assigned scratchpad output now supplies the correct usable area.
      placeInUsableArea(rule.defaultPosition);
      if (ScratchpadManager* scratchpad = m_server->scratchpadManager()) {
        scratchpad->syncViewPresentation(this);
      }
    } else if (!assignedScratchpad && !tiled()) {
      // The initial commit already applied the floating size rules. Re-requesting them here
      // races the client's first content-driven resize.
      placeInUsableArea(rule.defaultPosition);
      // Enable + clip the float against its home output now that per-output
      // visibility is resolved data-side (no per-render-pass pass to do it).
      if (m_workspace != nullptr) {
        m_workspace->syncViewPresentation(this);
        // layoutAttach only handles tiled arrivals.
        m_workspace->exitFullscreenForIncomingView(this);
      }
    }

    // Apply rule opacity: flush to scene buffers immediately so views on
    // inactive workspaces get the correct opacity when they become visible.
    if (rule.opacity) {
      m_ruleOpacity = static_cast<float>(*rule.opacity);
      setFadeAlpha(m_fadeAlpha);
    }

    const bool launchPlacementUsed = m_launchPlacementPending
        && !launchRuleOverride
        && (assignedLaunchScratchpad
            || (!assignedScratchpad && m_workspace != nullptr && m_workspace->id() == m_launchWorkspaceId));
    Output* preferredOutput = m_server->outputFromWlr(m_server->preferredOutput());
    Workspace* preferredWorkspace = preferredOutput != nullptr && preferredOutput->workspaceGroup() != nullptr
        ? preferredOutput->workspaceGroup()->active()
        : nullptr;
    // Removing an output invalidates its pending launch reservations. A late
    // root still gets ordinary fallback placement, but it must not displace
    // a visible window that already holds the seat on the surviving desktop.
    const bool launchOriginLost = firstMap && m_launchPlacementPending && m_launchWorkspace != nullptr
        && m_launchWorkspace->workspace == nullptr;
    const View* incumbent = launchOriginLost && !assignedScratchpad && !openingParented()
        ? View::fromSurface(m_server->seat()->wlr()->keyboard_state.focused_surface)
        : nullptr;
    const bool keepIncumbentFocus = incumbent != nullptr && incumbent != this && incumbent->shown();
    const bool launchPlacementSilent = keepIncumbentFocus
        || (launchPlacementUsed
            && (assignedLaunchScratchpad ? m_server->scratchpadManager()->activeOn(preferredOutput)
                            != m_server->scratchpadManager()->nameFor(this)
                                         : m_workspace != preferredWorkspace));
    if (m_launchPlacementPending) {
      clearLaunchPlacement(!launchPlacementUsed, !launchPlacementUsed);
    }

    updateForeignIdentity();
    updateForeignState();
    const auto deferredActivation = m_deferredActivation.take(m_server->activationContext());
    // An independent float must not cover fullscreen merely by opening. Explicit focus rules and activation can
    // reveal it, while dialogs retain their normal parent-aware opening behavior.
    const View* previousFocus = m_workspace != nullptr ? m_workspace->focusedView() : nullptr;
    const bool protectsFullscreen = !assignedScratchpad
        && !placedPinned()
        && !tiled()
        && !openingParented()
        && !requestedFullscreen()
        && !scheduledFullscreen()
        && !rule.defaultFullscreen.value_or(false)
        && m_workspace != nullptr
        && ((previousFocus != nullptr && previousFocus->scheduledFullscreen()) || m_workspace->floatingLayerRaised());
    const bool trusted = deferredActivation == DeferredActivationKind::Trusted;
    const auto focusOnMap = mapFocus(
        deferredActivation, rule.focusOnActivate.value_or(trusted || config().general.focusOnActivate),
        rule.defaultFocused.value_or(!protectsFullscreen)
    );
    const bool hiddenScratchpad = assignedScratchpad && !m_onActiveWorkspace;
    // A dialog of a window on a hidden workspace asks for attention there: it never takes the user off the workspace
    // they are on. A focus rule or a trusted activation still does.
    Workspace* openedOn = placementRoot()->m_workspace;
    const bool dialogElsewhere = openingParented()
        && focusOnMap != MapFocus::Activation
        && !rule.defaultFocused.value_or(false)
        && !pinned()
        && openedOn != nullptr
        && openedOn->group() != nullptr
        && openedOn->group()->active() != openedOn;
    const bool guardedOriginCurrent = !guardedOpening
        || (receipt && launchPlacementUsed && placed && !assignedScratchpad && !pinned()
        && receipt->receipt.validOrigin(FirstMapReceipt::Clock::now(), m_server->sessionActivityTicket()));
    if (guardedOriginCurrent && !m_server->sessionLocked() && focusOnMap != MapFocus::Background && !hiddenScratchpad
        && !launchPlacementSilent && !dialogElsewhere) {
      m_server->focusView(this, focusOnMap == MapFocus::Activation ? FocusReason::XdgActivation : FocusReason::Startup);
    } else if (dialogElsewhere || trusted || deferredActivation == DeferredActivationKind::Untrusted) {
      if (dialogElsewhere && focusOnMap != MapFocus::Background && acceptsKeyboardFocus()) {
        openedOn->setFocusedView(placementRoot());
      }
      setUrgent(true);
    }

    // Opening state is compositor-owned. Clients may restore a saved maximized
    // flag during this transition; only an explicit window rule or an honored
    // restore overrides the layout's initial size. A tiled restore under the
    // workspace's client_maximize = "edges" lands in the edges, above any rule column.
    const bool ruleMaximized = !openingParented() && rule.defaultMaximize && *rule.defaultMaximize;
    const bool restoredMaximized = honorsRestoredMaximize() && requestedMaximized();
    const bool restoreToEdges = restoredMaximized
        && m_workspace != nullptr
        && (tiled() || m_workspace->layoutMode() == LayoutMode::Floating)
        && m_workspace->layoutConfig().clientMaximize == ClientMaximize::Edges;
    if (placed && !assignedScratchpad && (ruleMaximized || (restoredMaximized && !restoreToEdges))) {
      setMaximized(true);
    }
    if (placed && !assignedScratchpad && restoreToEdges) {
      setMaximizedToEdges(true);
    }

    // After default_maximize so maximize-to-edges wins the column, but before
    // fullscreen: setFullscreen leaves and restores the maximize-to-edges state.
    // These two also present a window that opens into a scratchpad.
    if (placed && rule.defaultMaximizeToEdges && *rule.defaultMaximizeToEdges) {
      setMaximizedToEdges(true);
    }

    // Fullscreen after workspace + focus so the view lands in the right place.
    if (placed && rule.defaultFullscreen && *rule.defaultFullscreen) {
      setFullscreen(true);
    }

    if (placed) {
      settleOpeningAloneState();
    }

    if (transientParent() != nullptr) {
      raiseToTop();
    }

    if (draggedToplevel) {
      setFadeAlpha(1.0F);
      m_fade.snap(1.0);
    } else if (m_onActiveWorkspace) {
      const auto& animation = config().animation;
      const auto& open = animation.windowsIn;
      const bool customShader = effectRegistry().animationEffect(AnimationEvent::WindowsIn) != nullptr;
      m_customFade = animation.enabled && open.enabled && customShader;
      const bool animates = animation.enabled && open.enabled && (open.style != "none" || customShader);
      const bool tiledMember =
          tiled() && !layoutFullscreen() && m_workspace != nullptr && m_workspace->layout().columnOf(this) >= 0;
      if (!animates) {
        setFadeAlpha(1.0F);
        m_fade.snap(1.0);
      } else if (tiledMember) {
        // The admitting arrange places a tiled member and starts its windows_in in the final slot, alongside any
        // windows_move reflow that makes room for it. An overview card follows that same reveal.
        deferTiledOpening();
      } else {
        const std::optional<wlr_box> icon = std::exchange(m_launchIconBox, std::nullopt);
        if (!tiled() && !layoutFullscreen() && m_presentation.width() > 0 && m_presentation.height() > 0) {
          m_openingFloatingSize = std::array{m_presentation.width(), m_presentation.height()};
        }
        setFadeAlpha(0.0F);
        m_fade.snap(0.0);
        m_fade.retarget(1.0, open.durationMs, open.curve);

        // Floating and fullscreen windows tween themselves.
        if (!m_customFade && (open.style == "popin" || open.style == "zoom")) {
          const double scale = std::clamp(open.style == "zoom" ? 0.5 : open.scale, 0.0, 1.0);
          if (layoutFullscreen()) {
            // The output box this window rests in is assigned by the arrange that follows this map, so the inset is
            // applied against that box on every fade tick instead of tweening a node it has not been placed in yet.
            m_openingScale = scale;
            m_openingFrom = icon;
            const wlr_box area = fullscreenLayoutBox();
            setLayoutTarget(area.x, area.y);
            presentBox(area);
          } else {
            growFloatingOpen(icon, scale);
          }
        } else if (!m_customFade && open.style == "slide") {
          if (layoutFullscreen()) {
            m_openingSlide = kOpenSlidePx;
            const wlr_box area = fullscreenLayoutBox();
            setLayoutTarget(area.x, area.y);
            presentBox(area);
          } else {
            const int targetX = layoutX();
            const int targetY = layoutY();
            setScenePosition(targetX, targetY + kOpenSlidePx);
            m_posX.snap(targetX);
            m_posY.snap(targetY + kOpenSlidePx);
            m_posY.retarget(targetY, open.durationMs, open.curve);
          }
        }
        scheduleFrame();
      }
    }

    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewMapped(this);
    }
    m_server->updateIdleInhibit();
    if (Output* output = currentOutput()) {
      output->updateHdr();
    }
    if (m_displacedHome) {
      // Snapshot peers retain their member ids while this view is unmapped.
      // Replay their shared structure now that this member is visible again.
      m_server->scheduleDisplacedViewRestore();
    }
    // Opening rules resolve before default_floating and default_pinned move the window, so the state selectors may
    // pick a different set of dynamic effects than the ones applied above.
    applyDynamicRules();
    syncMinimizeEligibility();
    if (draggedToplevel) {
      m_server->seat()->toplevelDrags().mapped(this, restoreTiled && !assignedScratchpad);
    }
    if (receipt) {
      if (const auto reply = receipt->reply.lock()) {
        // Report the actual final role and destination, not the configure
        // or activation request. A lock or rule override is not an ACK.
        const auto* focused = m_server->seat()->wlr()->keyboard_state.focused_surface;
        const auto* output = currentOutput();
        const auto sessionTicket = m_server->sessionActivityTicket();
        const bool accepted = receipt->receipt.consume(
            {
                .firstMap = firstMap,
                .usedOrdinaryLaunchOrigin = launchPlacementUsed && placed && !assignedScratchpad && !pinned(),
                .visibleAndFocused = onActiveWorkspace() && focused == rootSurface()
                    && output != nullptr && output->wlr()->enabled,
                .sessionUnlocked = !m_server->sessionLocked(),
                .sessionTicket = sessionTicket,
                .workspace = workspace(),
                .output = output,
            },
            FirstMapReceipt::Clock::now()
        );
        if (accepted && workspace() != nullptr) {
          const auto activation = workspace()->activationTicket();
          reply->publish(true, sessionTicket,
              [target = Ref<View>(this), space = Ref<Workspace>(workspace()),
               output = Ref<Output>(currentOutput()), activation] {
                return target && space && output && target->mapped() && target->onActiveWorkspace()
                    && target->activated() && target->workspace() == space.get() && target->currentOutput() == output.get()
                    && space->active() && space->activationCurrent(activation) && output->wlr()->enabled;
              });
        } else {
          reply->publish(false, sessionTicket);
        }
      }
    }
  }

  void View::handleUnmap(bool animateClose) {
    // Closing a window makes a dozen scene changes; each would walk every other window.
    const SceneUpdateBatch batch(m_server->scene());
    m_server->xdgSessionWindowUnmapping(m_toplevel);
    m_server->seat()->toplevelDrags().unmapped(this);
    if (m_effectSelectionIdle != nullptr) {
      wl_event_source_remove(m_effectSelectionIdle);
      m_effectSelectionIdle = nullptr;
    }
    // Attachments leave before anything below hides or tears down this window's frame, which holds them.
    releaseAttachments();
    if (attached()) {
      const bool heldInput = View::fromSurface(m_server->seat()->wlr()->keyboard_state.focused_surface) == this;
      View* root = placementRoot();
      unlinkAttachment();
      if (heldInput) {
        m_server->focusView(root, FocusReason::Directional);
      }
    }
    Workspace* closingWorkspace = m_workspace;
    Cursor* cursor = m_server->cursor();
    wlr_seat* seat = m_server->seat()->wlr();
    const Overview* overview = m_server->overview();
    View* pointerView = nullptr;
    if (cursor != nullptr) {
      wlr_surface* pointerSurface = nullptr;
      double pointerSx = 0.0;
      double pointerSy = 0.0;
      LayerSurface* pointerLayer = nullptr;
      pointerView =
          m_server->viewAt(cursor->wlr()->x, cursor->wlr()->y, &pointerSurface, &pointerSx, &pointerSy, &pointerLayer);
      if (pointerLayer != nullptr) {
        pointerView = nullptr;
      }
    }
    const bool focusRevealedTile = closingWorkspace != nullptr
        && closingWorkspace->focusedView() == this
        && closingWorkspace->active()
        && tiled()
        && !shellParentRequested()
        && config().input.focus.followsMouseEnabled()
        && !m_server->sessionLocked()
        && m_server->exclusiveKeyboardLayer() == nullptr
        && (overview == nullptr || !overview->active())
        && cursor != nullptr
        && cursor->isPassthrough()
        && seat->drag == nullptr
        && seat->pointer_state.button_count == 0
        && View::fromSurface(seat->keyboard_state.focused_surface) == this
        && pointerView == this
        && wlr_box_contains_point(&m_presentedBox, cursor->wlr()->x, cursor->wlr()->y);
    const double closePointerX = cursor != nullptr ? cursor->wlr()->x : 0.0;
    const double closePointerY = cursor != nullptr ? cursor->wlr()->y : 0.0;

    setUrgent(false);
    m_fullscreenRestoreBox.reset();
    clearSnapState();
    m_xCompositorFullscreen = false;
    const bool wasPinned = placedPinned();
    transitionPlacement({.event = PlacementEvent::Unmap});
    if (wasPinned) {
      if (m_workspace != nullptr) {
        setSceneParent(m_workspace->viewLayer(false));
        setOnActiveWorkspace(m_workspace->active());
      }
    }
    if (m_server->scratchpadManager() != nullptr) {
      m_server->scratchpadManager()->remove(this);
    }
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewUnmapped(this, animateClose);
    }
    // The flyout's view reference clears below; left open it would keep the sheet and its keys with no window.
    if (SnapFlyout* flyout = m_server->snapFlyout(); flyout != nullptr && flyout->active() && flyout->view() == this) {
      flyout->close(false);
    }
    // Replacement focus can hide the closing tab. Capture while its current visibility still decides eligibility.
    const CloseSnapshotId snapshot = animateClose ? beginCloseAnimation() : kInvalidCloseSnapshot;
    // After the close capture, so a minimized window closes unseen. The live node is not re-enabled: a remap shows the
    // window normally.
    if (m_minimized) {
      m_minimized = false;
      m_hiddenTile.reset();
      if (m_foreign != nullptr) {
        wlr_foreign_toplevel_handle_v1_set_minimized(m_foreign, false);
      }
    }
    invalidateRefs();
    // Choose the layout neighbor while this view still belongs to the layout. Waiting for destroy loses that position.
    // It remains the fallback when the pointer did not belong to the closing tile or no survivor takes its place.
    if (m_workspace != nullptr && m_workspace->focusedView() == this) {
      View* replacement = m_workspace->focusReplacementForRemoval(this);
      if (replacement != nullptr) {
        // The layout judges the pair once this column is gone, so the reveal this unblocks may only fit the survivor.
        m_workspace->noteRemovalOfFocusedColumn(m_workspace->layout().columnOf(this));
        if (m_workspace->active() && !m_server->sessionLocked()) {
          m_server->focusView(replacement, FocusReason::Directional);
        } else {
          m_workspace->setFocusedView(replacement);
        }
      } else {
        m_workspace->setFocusedView(nullptr);
      }
    }
    // The closing snapshot must retain any in-flight opening shader first.
    wlr_scene_node_clear_animations(&m_contentTree->node);
    m_dragSlotBound = false;
    // The snapshot holds the frozen deformation; the live sheet ends here.
    m_dragPhysics = DragPhysics{};
    // The window slots leave with the snapshot; a remap binds them again.
    if (m_effects.needsSurface()) {
      wlr_surface* surface = rootSurface();
      clearWindowEffectSlots(toplevelSurfaceTreeNode(m_contentTree, surface));
      if (m_captureScene != nullptr) {
        clearWindowEffectSlots(toplevelSurfaceTreeNode(&m_captureScene->tree, surface));
      }
    }
    cancelFadeAnimation();
    // The workspace owns the snapshot's visibility and its slide translation from here.
    if (snapshot != kInvalidCloseSnapshot && m_workspace != nullptr) {
      m_workspace->trackCloseSnapshot(snapshot, m_presentedBox);
    }
    cancelSizeAnimation();
    m_tiledSizeRequest.reset();
    m_layoutPresentationHeld = false;
    cancelPositionAnimation();
    dropLift();
    m_ssdFrame.reset();
    m_decoration.setBordersEnabled(false);
    m_decoration.hideEffects();
    m_presentation.setBackdropEnabled(false);
    if (currentFullscreen() || scheduledFullscreen()) {
      // Move out of the fullscreen layer back to the normal workspace/xdg tree.
      setSceneParent(m_workspace ? m_workspace->viewLayer(tiled()) : m_server->xdgTree());
    }
    const bool hadRuntimeEffects = m_effects.slot(EffectKind::Border).runtimeSelector.has_value()
        || m_effects.slot(EffectKind::Window).runtimeSelector.has_value();
    transitionLifecycle(LifecycleEvent::Unmap);
    if (m_workspace != nullptr) {
      m_workspace->syncFloatingStack(this);
    }
    m_effects.detach();
    m_effects.resetSlots();
    if (hadRuntimeEffects) {
      m_server->effects().prepare(m_server->renderer());
    }
    m_openingParentRequested = false;
    m_launchToken.reset();
    m_acceptClientMaximizeRequests = false;
    m_consumeRestoredMaximizeRequest = false;
    m_acceptClientMaximizeSerial.reset();
    if (m_acceptClientMaximizeIdle != nullptr) {
      wl_event_source_remove(m_acceptClientMaximizeIdle);
      m_acceptClientMaximizeIdle = nullptr;
    }
    m_presence = {};
    m_server->updateIdleInhibit();
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      Output* output = m_workspace->group()->output();
      output->updateVrr();
      output->updateHdr();
      if (ScratchpadManager* scratchpad = m_server->scratchpadManager()) {
        scratchpad->syncStacking(output);
      }
    }
    m_server->scheduleIpcWindowsEvent();
    m_server->scheduleIpcWorkspacesEvent();
    m_positioned = false;
    m_presentedTiledBox = {};
    if (m_workspace != nullptr) {
      if (tiled()) {
        m_workspace->holdCloseSnapshot(snapshot);
      }
      m_workspace->layoutDetach(this, tiled());
      if (focusRevealedTile) {
        // The scene may still be animating from its old geometry. Arrange now, then read the authoritative layout
        // targets once so compositor motion cannot produce a chain of hover focus changes.
        m_workspace->flushArrange();
        View* replacement = tiledViewAtLayoutPoint(*m_workspace, closePointerX, closePointerY);
        if (replacement != nullptr && m_workspace->focusedView() != replacement) {
          m_server->focusView(replacement, FocusReason::PointerHover);
        }
      }
    }
    leaveForeignOutput();
    setForeignActivated(false);
    invalidateRefs();
    if (m_onActiveWorkspace) {
      m_server->cursor()->refocusAfterSceneChange();
    }
    // Detaching a browser's last tab can unmap the origin while a different
    // toplevel is being carried by that same data drag. Any other grab ends
    // only when it holds this window or its workspace's layout.
    const View* carried = m_server->cursor()->toplevelDragView();
    if (!m_server->cursor()->isPassthrough()
        && (carried == this || (carried == nullptr && m_server->cursor()->grabDependsOn(this)))) {
      m_server->cursor()->resetMode();
    }
    m_initialTitleRulesSettled = false;
    m_initialContentTypeRulesSettled = false;
    m_initialRules = {};
    m_initialRuleHistory.clear();
    m_initialRuleState = {};
    m_initialRulesAppId.reset();
    m_initialRulesTitle.reset();
    m_initialRulesXdgTag.reset();
    m_initialRulesContentType = ContentType::None;
    m_namedScrollingColumnName.reset();
    m_namedScrollingColumnOrder.reset();
    m_ownsNamedScrollingColumnExtent = false;
    m_ruleOpacity = 1.0F;
    m_appliedRuleState = {};
    // An unmapped window keeps no layout state. The detach released its alone effect when the column survives it.
    m_aloneEffectsActive = false;
    m_aloneAction = AloneAction::None;
    m_lastAloneDelta = {};
    m_aloneSavedWidthFrac.reset();
    m_aloneOpeningSeed = AloneSeed::None;
    m_maximizeRestore.reset();
    clearFloatingSizeRequest();
    m_pendingFloatingWidthPx.reset();
    m_pendingFloatingHeightPx.reset();
    m_pendingFloatingWidth.reset();
    m_pendingFloatingHeight.reset();
    m_pendingFloatingPosition.reset();
    m_savedScrollingExtentPx.reset();
    m_savedScrollingExtent.reset();
    if (m_displacedHome) {
      m_server->scheduleDisplacedViewRestore();
    }
  }

  void View::syncContentType(wlr_surface* committedSurface) {
    if (committedSurface != nullptr) {
      const auto committed = std::ranges::find_if(m_viewSurfaceWatches, [committedSurface](const auto& watch) {
        return watch->surface == committedSurface;
      });
      if (committed != m_viewSurfaceWatches.end()) {
        (*committed)->contentType = m_server->surfaceContentType(committedSurface);
      }
    }

    struct Context {
      const View* view;
      ContentType effective = ContentType::None;
    } context{this};
    wlr_surface_for_each_surface(
        rootSurface(),
        [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* data) {
          auto& context = *static_cast<Context*>(data);
          const auto watch = std::ranges::find_if(context.view->m_viewSurfaceWatches, [surface](const auto& candidate) {
            return candidate->surface == surface;
          });
          if (watch == context.view->m_viewSurfaceWatches.end()) {
            return;
          }

          if (contentTypePriority((*watch)->contentType) > contentTypePriority(context.effective)) {
            context.effective = (*watch)->contentType;
          }
        },
        &context
    );
    const ContentType next = context.effective;
    if (next == m_contentType) {
      return;
    }
    m_contentType = next;
    m_server->scheduleIpcWindowsEvent();
    if (mapped()) {
      if (!m_initialContentTypeRulesSettled && next != ContentType::None) {
        m_initialContentTypeRulesSettled = true;
        m_initialRulesContentType = next;
        applyWindowRules();
        m_server->updateGame();
        return;
      }
      applyDynamicRules();
      m_server->updateGame();
    }
  }

  bool View::presentationOwed() const {
    const Cursor* cursor = m_server->cursor();
    return m_tiledSizeRequest
        || m_floatingSizeConfigure
        || m_heldFrame
        || m_openingFloatingSize
        || m_placeWhenClientSized
        || m_floating.anchor()
        || programsPresentedBuffers()
        || openingAnimationActive()
        || openingInsetActive()
        // The scene's own commit handler put a centred fullscreen surface back at the corner.
        || m_presentation.offsetX() != 0
        || m_presentation.offsetY() != 0
        || (cursor != nullptr && cursor->isResizingWorkspace(m_workspace));
  }

  CommitLook::Role View::committedRole() const {
    wlr_surface* surface = rootSurface();
    const wlr_alpha_modifier_surface_v1_state* alpha = wlr_alpha_modifier_v1_get_surface_state(surface);
    const BackgroundEffectManager* effects = m_server->backgroundEffects();
    const DskSurfaceManager* dsk = m_server->dskSurfaces();
    return {
        .geometry = geometryBox(),
        .hints = sizeHints(),
        .configureSerial = m_toplevel != nullptr ? m_toplevel->base->current.configure_serial : 0,
        .mapped = mapped(),
        .fullscreen = currentFullscreen(),
        .maximized = currentMaximized(),
        .dskSurface = dsk != nullptr && dsk->state(surface) != nullptr,
        .shapeGlass = shapeGlassState() != nullptr,
        .alpha = alpha != nullptr ? alpha->multiplier : 1.0,
        .blur = effects != nullptr ? effects->blurRegion(surface) : nullptr,
        .shape = m_xsurface != nullptr ? m_server->xwayland()->surfaceShape(surface) : nullptr,
    };
  }

  void View::handleCommit(bool reconfigureOpeningState) {
    ANDROMEDA_ZONE("View::handleCommit");
    // Client transparency can change on any commit. An unmap commit reaches here after handleUnmap hid the backdrop.
    if (mapped()) {
      m_presentation.setFullscreenOpaque(fullscreenOpaque());
      syncOverBlack();
    }
    updateShapeGlass();
    if (m_captureScene != nullptr) {
      // Restrict the capture to the window geometry. Client subsurfaces
      // remain visible, while buffer content outside the declared window is
      // excluded. Window-owned popups are separate children and remain part
      // of the isolated scene.
      const wlr_box captureClip = committedContentBox();
      wlr_scene_subsurface_tree_set_clip(&m_captureScene->tree.node, &captureClip);
    }
    syncXwaylandShape();
    if (openingConfigurePending() || reconfigureOpeningState) {
      // Resolve window rules early to influence initial tiled/float decision and size.
      WindowRuleState openingState = ruleState();
      openingState.focused = false;
      openingState.floating = !looksTiled();
      openingState.alone = false;
      ResolvedWindowRule rule = resolveWindowRules(
          config(), ruleText(appId()), ruleText(title()), m_xdgTag, m_contentType, openingState, m_server->uptimeMs()
      );
      applyOpeningRestore(rule, OpeningRestorePhase::Configure);
      ScratchpadManager* scratchpadManager = m_server->scratchpadManager();
      const bool launchRuleOverride = m_launchPlacementPending
          && (rule.defaultOutput.has_value()
              || rule.defaultWorkspace.has_value()
              || rule.defaultScratchpad.has_value());
      const std::string_view openingScratchpad = rule.defaultScratchpad
          ? std::string_view(*rule.defaultScratchpad)
          : (m_launchPlacementPending && !launchRuleOverride && !rule.defaultPinned.value_or(false)
                 ? std::string_view(m_launchScratchpad)
                 : std::string_view{});
      const bool openingInScratchpad = !openingScratchpad.empty()
          && scratchpadManager != nullptr
          && scratchpadManager->hasScratchpad(openingScratchpad);
      const bool passiveUtility = passiveXwaylandUtility();
      bool wantTiled = !m_server->seat()->toplevelDrags().attached(m_toplevel)
          && !passiveUtility
          && !openingInScratchpad
          && !rule.defaultPinned.value_or(false)
          && (rule.defaultFloating ? !*rule.defaultFloating : looksTiled());
      if (passiveUtility) {
        // The opening configure carries the frame's position, so start it where the client put the window.
        const XwaylandRegion region = m_server->xwayland()->ordinaryRegionAtX(m_xsurface->x, m_xsurface->y);
        setPosition(region.toLayoutX(m_xsurface->x), region.toLayoutY(m_xsurface->y));
      }

      // Resolve the workspace this view will attach to, so the output and layout that will actually arrange it are the
      // ones that size the first configure.
      Workspace* launchWorkspace = m_launchWorkspace != nullptr ? m_launchWorkspace->workspace : nullptr;
      Output* fullscreenOutput = requestedFullscreenOutput();
      Workspace* target = launchRuleOverride
          ? nullptr
          : (m_workspace != nullptr ? m_workspace : (fullscreenOutput != nullptr ? nullptr : launchWorkspace));
      Output* preferred = greeterMode() ? greeterOutputFor(*m_server, this)
          : fullscreenOutput != nullptr ? fullscreenOutput
                                        : m_server->outputFromWlr(m_server->preferredOutput());
      WorkspaceGroup* targetGroup = target != nullptr && !greeterMode()
          ? target->group()
          : windowRuleWorkspaceGroup(*m_server, rule, preferred != nullptr ? preferred->workspaceGroup() : nullptr);
      if (target == nullptr || greeterMode()) {
        target = windowRuleWorkspace(targetGroup, rule);
      }

      const LayoutMode targetMode = target != nullptr ? target->layoutMode() : resolveGlobalLayout(config()).mode;
      wantTiled = wantTiled && targetMode != LayoutMode::Floating;
      m_openingTile = wantTiled;
      m_openingSplitTile = wantTiled && targetMode != LayoutMode::Scrolling;

      // A window that opens in the only tiled column is configured in its `match.is_alone` state right away, instead
      // of showing one frame at the size its not-alone rules give it. Alone-ness depends on the workspace those rules
      // select, so this is a second pass, and it overrides only the settings the alone effect owns. Fullscreen and
      // maximize-to-edges still need this window to be the only tile in that column. A state that neither the client
      // nor the not-alone rules asked for is recorded as the alone rules' own, for map to hand to that effect.
      const bool openingSoleTiled = target == nullptr || target->isOnlyTiledView(this);
      ResolvedWindowRule alone = resolveRulesWithAlone(true);
      const bool openingAlone = wantTiled
          && (target == nullptr
              || target->wouldBeAloneInLayout(
                  this, alone.defaultScrollingColumn.value_or(""), alone.defaultScrollingColumnOrder
              ));
      if (openingAlone) {
        if (!openingSoleTiled) {
          alone.defaultFullscreen.reset();
          alone.defaultMaximizeToEdges.reset();
        }
        const bool seedFullscreen = alone.defaultFullscreen.value_or(false) && !rule.defaultFullscreen.value_or(false);
        const bool seedMaximizeToEdges =
            alone.defaultMaximizeToEdges.value_or(false) && !rule.defaultMaximizeToEdges.value_or(false);
        const bool seedMaximized =
            (alone.defaultMaximize.value_or(false) && !openingParented() && !rule.defaultMaximize.value_or(false))
            || seedMaximizeToEdges;
        // A client's restored maximize flag only blocks alone ownership when we honor it. Otherwise alone seeds as
        // usual and the restore is ignored (and consumed after map if the client re-asserts it).
        const bool clientOwnsRestoredMaximize = honorsRestoredMaximize() && requestedMaximized();
        if (seedFullscreen && !requestedFullscreen()) {
          m_aloneOpeningSeed = AloneSeed::Fullscreen;
        } else if (seedMaximized && !requestedFullscreen() && !clientOwnsRestoredMaximize) {
          m_aloneOpeningSeed = seedMaximizeToEdges ? AloneSeed::MaximizeToEdges : AloneSeed::Maximize;
        }
        if (openingSoleTiled) {
          rule.defaultFullscreen = alone.defaultFullscreen;
          rule.defaultMaximizeToEdges = alone.defaultMaximizeToEdges;
        }
        rule.defaultMaximize = alone.defaultMaximize;
        rule.defaultScrollingExtentPx = alone.defaultScrollingExtentPx;
        rule.defaultScrollingExtent = alone.defaultScrollingExtent;
        rule.defaultScrollingColumn = alone.defaultScrollingColumn;
        rule.defaultScrollingColumnOrder = alone.defaultScrollingColumnOrder;
      }

      const bool wantFullscreen =
          greeterMode() || (!openingInScratchpad && requestedFullscreen()) || (rule.defaultFullscreen && *rule.defaultFullscreen);
      const bool layoutMaximizeToEdges =
          (target != nullptr ? target->layoutConfig().clientMaximize : config().layout.clientMaximize)
          == ClientMaximize::Edges;
      const bool wantMaximizeToEdges = openingInScratchpad
          ? !wantFullscreen && rule.defaultMaximizeToEdges && *rule.defaultMaximizeToEdges
          : (rule.defaultMaximizeToEdges && *rule.defaultMaximizeToEdges)
              || (honorsRestoredMaximize() && requestedMaximized() && layoutMaximizeToEdges);
      const bool wantMaximized = openingInScratchpad
          ? wantMaximizeToEdges
          : (!openingParented() && rule.defaultMaximize && *rule.defaultMaximize)
              || wantMaximizeToEdges
              || (honorsRestoredMaximize() && requestedMaximized());

      if (auto* dsk = m_server->dskSurfaces(); dsk != nullptr && m_toplevel != nullptr) {
        const auto* state = dsk->state(rootSurface());
        m_cardFrame = state != nullptr ? state->cardFrame : std::nullopt;
        if (m_cardFrame.has_value()) {
          m_decoration.applyRule(rule, *m_cardFrame && !wantsTitleBar(titleBarModeFor(rule.titleBar, target)));
          const int radius = nestedRadius(m_decoration.cornerRadius(), m_decoration.totalBorderWidth());
          dsk->sendFrameRadius(rootSurface(), wantFullscreen || wantMaximizeToEdges ? 0 : radius);
        }
      }

      Output* targetOutput = targetGroup != nullptr ? targetGroup->output() : preferred;
      if (openingInScratchpad) {
        targetOutput = scratchpadManager->presentationOutput(openingScratchpad, targetOutput);
      }

      // With prefer_no_csd, floating windows are told they are tiled too, so client decorations drop the rounded
      // corners and shadows the border cannot follow.
      const bool tiledEdges = wantTiled || config().appearance.preferNoCsd;
      setTiledState(tiledEdges ? WLR_EDGE_TOP | WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT : 0);

      const wlr_box usable =
          openingUsableArea(targetOutput, !wantTiled && !wantFullscreen && !wantMaximized && !wantMaximizeToEdges);
      constexpr int kConfigureBoundsSince = 4; // xdg-shell configure_bounds; wlroots asserts the version
      if (!wantFullscreen && m_toplevel != nullptr && wl_resource_get_version(m_toplevel->resource) >= kConfigureBoundsSince) {
        wlr_xdg_toplevel_set_bounds(m_toplevel, usable.width, usable.height);
      }
      if (wantFullscreen) {
        // An X11 client can request fullscreen before its first buffer. The request event is too early to configure,
        // but the role preserves it in requested state for us to honor now.
        setFullscreenState(true);
        wlr_box fullArea{};
        wlr_output* initialOutput = targetOutput != nullptr ? targetOutput->wlr() : m_server->preferredOutput();
        if (initialOutput != nullptr) {
          wlr_output_layout_get_box(m_server->outputLayout(), initialOutput, &fullArea);
        }
        if (fullArea.width > 0 && fullArea.height > 0) {
          configureSize(fullArea.width, fullArea.height);
        }
      } else if (wantTiled) {
        // No workspace yet (no output, or none active): fall back to a throwaway layout built from the global config,
        // so the sizing rule stays the layout's either way.
        const ResolvedLayoutConfig globalConfig =
            target != nullptr ? ResolvedLayoutConfig{} : resolveGlobalLayout(config());
        std::unique_ptr<Layout> fallbackLayout;
        if (target == nullptr) {
          fallbackLayout = createLayout(globalConfig.mode);
          fallbackLayout->setConfig(&globalConfig);
        }
        const Layout& layout = target != nullptr ? target->layout() : *fallbackLayout;
        const wlr_box tiledArea =
            target != nullptr ? target->tiledArea() : applyLayoutStruts(usable, globalConfig.struts);

        Layout::InitialSize initial;
        const std::optional<Layout::InitialSize> namedScrollingColumnInitial =
            target != nullptr && rule.defaultScrollingColumn
            ? target->initialNamedScrollingColumnSize(
                  this, tiledArea, *rule.defaultScrollingColumn, rule.defaultScrollingColumnOrder, wantMaximized
              )
            : std::nullopt;
        if (wantMaximizeToEdges) {
          initial = {.width = usable.width, .height = usable.height};
        } else if (namedScrollingColumnInitial) {
          initial = *namedScrollingColumnInitial;
        } else if (wantMaximized && target != nullptr) {
          initial = target->initialMaximizedSize(this, tiledArea);
        } else {
          initial = layout.initialSize(
              tiledArea, wantMaximized, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx,
              target != nullptr ? target->focusedView() : nullptr
          );
        }
        const ResolvedLayoutConfig& openingLayout = target != nullptr ? target->layoutConfig() : globalConfig;
        const bool opensTabbed = openingLayout.tabs.defaultDisplay == ColumnDisplay::Tabbed
            || rule.defaultColumnDisplay.value_or(ColumnDisplay::Normal) == ColumnDisplay::Tabbed;
        if (!wantMaximizeToEdges
            && wantsTitleBar(titleBarModeFor(rule.titleBar, target))
            && !opensTabbed) {
          initial.height = std::max(1, initial.height - windowTitleBarHeight());
        }
        const SizeHints hints = sizeHints();
        // A minimum larger than the output must not push the window off it: the usable area caps the opening size,
        // and configure_bounds tells the client to lower its minimum.
        const int width = (initial.width > 0 && !wantMaximizeToEdges)
            ? std::min(clampWidth(initial.width, hints), usable.width)
            : initial.width;
        const int height = (initial.height > 0 && !wantMaximizeToEdges)
            ? std::min(clampHeight(initial.height, hints), usable.height)
            : initial.height;
        configureSize(width, height);
        if (wantMaximized) {
          setMaximizedState(true);
        }

        // Keep floating defaults symbolic until the first float transition, when the target usable area is known.
        m_pendingFloatingWidthPx = rule.defaultFloatingWidthPx;
        m_pendingFloatingHeightPx = rule.defaultFloatingHeightPx;
        m_pendingFloatingWidth = rule.defaultFloatingWidth;
        m_pendingFloatingHeight = rule.defaultFloatingHeight;
        m_pendingFloatingPosition = rule.defaultPosition;
      } else {
        if (wantMaximized) {
          // The maximized box, as placeFloatingMaximized sizes it after map: not a floating size the client may adopt.
          const int titleBar = wantsTitleBar(titleBarModeFor(rule.titleBar, target)) ? windowTitleBarHeight() : 0;
          const wlr_box box = wantMaximizeToEdges
              ? usable
              : floatingMaximizedBox(usable, target != nullptr ? &target->layoutConfig() : nullptr, titleBar);
          configureSize(box.width, box.height);
          setMaximizedState(true);
          m_maximizeRestore = ClientSizedRestore{};
        } else {
          const auto [width, height] = ruleFloatingSize(rule, usable);
          requestFloatingSize(width, height);
        }

        // Keep the configured unit until the window first enters the scrolling layout.
        m_savedScrollingExtentPx = rule.defaultScrollingExtentPx;
        m_savedScrollingExtent = rule.defaultScrollingExtent;
      }
    }
    // Asked before the requests below settle: the commit that answers one has a frame to update.
    const bool owed = presentationOwed();
    const bool newLook = m_commitLook.take(rootSurface(), committedRole());
    trackDeclaredGeometry();
    commitFloatingSize();
    (void)settleTiledSizeRequest();
    if (const Cursor* cursor = m_server->cursor(); cursor != nullptr
        && m_workspace != nullptr
        && cursor->isResizingWorkspace(m_workspace)
        && !tiledSizeRequestInFlight()) {
      m_workspace->requestSlotSize(this);
    }
    if (owed || newLook) {
#ifdef ANDROMEDA_TEST_IPC
      ++m_commitPresentations;
#endif
      applyCornerRadius();
      // Re-apply the owner's frame and clip, also mid-slide: a new size resets the buffer's. A tiled commit is not a
      // resize request: Chromium can change its geometry without changing configure, but the layout still owns its box.
      if (mapped() && tiled() && m_workspace != nullptr && (m_workspace->active() || m_workspace->switchTransitionActive())) {
        m_workspace->syncViewPresentation(this);
      } else if (mapped() && !tiled()) {
        if (scheduledFullscreen() && m_onActiveWorkspace) {
          // Keep fullscreen placement authoritative; the xdg scene helper just
          // reset the surface offset for this commit.
          applyFullscreenLayout();
        } else {
          syncFloatingResizePosition();
          adoptFloatingClientSize();
          // Enable + clip through the current presentation owner.
          syncOwnedPresentation();
        }
      } else {
        updateBlur();
        updateShadow();
      }
      updateForeignState();
    }
    if (Output* output = currentOutput()) {
      output->updateHdr();
    }
    // The commit that leaves fullscreen uncovers top-layer surfaces, so an exclusive one takes the seat back.
    if (m_committedFullscreen && !currentFullscreen() && mapped()) {
      if (LayerSurface* layer = m_server->exclusiveKeyboardLayer()) {
        layer->focus();
      }
    }
    // Until this commit the window still filled the display, and with it the variable refresh stayed on.
    if (m_committedFullscreen != currentFullscreen()) {
      if (Output* output = currentOutput()) {
        output->updateVrr();
      }
    }
    m_committedFullscreen = currentFullscreen();
    if (mapped() && m_acceptClientMaximizeSerial && configureSettled(*m_acceptClientMaximizeSerial)) {
      m_acceptClientMaximizeSerial.reset();
      m_acceptClientMaximizeRequests = true;
    }
    // The first root commit after the opening gate settles the restore sequence.
    // A later maximize request is client intent and must not be consumed.
    if (mapped() && m_acceptClientMaximizeRequests) {
      m_consumeRestoredMaximizeRequest = false;
    }
    // Parent trees can move the window without a setScenePosition; keep the X server's idea of it current.
    if (mapped() && m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
    const wlr_box content = committedContentBox();
    if (content.width != m_ipcContentSize.width || content.height != m_ipcContentSize.height) {
      m_ipcContentSize = {.width = content.width, .height = content.height};
      if (mapped()) {
        m_server->scheduleIpcWindowsEvent();
      }
    }
  }

  void View::roleDestroyed() {
    const SceneUpdateBatch batch(m_server->scene());
    transitionConfigure(ConfigureEvent::Destroy);
    cancelFadeAnimation();
    cancelPositionAnimation();
    leaveForeignOutput();
    if (m_foreign != nullptr) {
      wl_list_remove(&m_foreignActivate.link);
      wl_list_remove(&m_foreignClose.link);
      wl_list_remove(&m_foreignMinimize.link);
      wl_list_remove(&m_foreignRectangle.link);
      wl_list_remove(&m_foreignDestroy.link);
      wlr_foreign_toplevel_handle_v1_destroy(m_foreign);
      m_foreign = nullptr;
    }
    if (m_extForeign != nullptr) {
      wl_list_remove(&m_extForeignDestroy.link);
      wlr_ext_foreign_toplevel_handle_v1_destroy(m_extForeign);
      m_extForeign = nullptr;
    }
    if (m_captureSource != nullptr) {
      wl_list_remove(&m_captureSourceDestroy.link);
      m_captureSourceDestroy.link.next = nullptr;
      m_captureSource = nullptr;
    }
    dropThumbnailSources();

    clearViewSurfaceWatches();

    for (wl_listener* listener :
         {&m_map, &m_unmap, &m_commit, &m_destroy, &m_requestMove, &m_requestResize, &m_requestMaximize,
          &m_requestMinimize, &m_requestWindowMenu, &m_requestFullscreen, &m_setParent, &m_setTitle, &m_setAppId, &m_configure, &m_pingTimeout, &m_xRequestConfigure,
          &m_xRequestActivate, &m_xSetHints, &m_xShapeChanged, &m_setDecorations}) {
      removeListener(*listener);
    }
    m_sceneTree->node.data = nullptr;
    m_contentTree->node.data = nullptr;
    if (m_toplevel != nullptr) {
      m_toplevel->base->data = nullptr;
    } else {
      m_xsurface->data = nullptr;
    }
    m_server->removeView(this);
  }
} // namespace andromeda
