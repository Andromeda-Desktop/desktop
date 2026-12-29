#include "seat/focus.h"

#include "chrome/ssd_frame.h"
#include "core/log.h"
#include "core/session_state.h"
#include "layer/layer_surface.h"
#include "layout/layout.h"
#include "model/layer_surfaces.h"
#include "model/output_policy_port.h"
#include "output/output.h"
#include "output/screens.h"
#include "policy/cursor_part.h"
#include "policy/overview_part.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "policy/server_requests.h"
#include "scene/node.h"
#include "scene/scene_layers.h"
#include "seat/focus_grab.h"
#include "seat/keyboards.h"
#include "settings/input_settings.h"
#include "view/view.h"
#include "view/windows.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {
    constexpr Logger kLog("focus");

    constexpr std::string_view focusReasonName(FocusReason reason) {
      switch (reason) {
      case FocusReason::Directional:
        return "directional";
      case FocusReason::PointerPress:
        return "pointer-press";
      case FocusReason::PointerHover:
        return "pointer-hover";
      case FocusReason::PointerScene:
        return "pointer-scene";
      case FocusReason::Grab:
        return "grab";
      case FocusReason::DragDrop:
        return "drag-drop";
      case FocusReason::Gesture:
        return "gesture";
      case FocusReason::Startup:
        return "startup";
      case FocusReason::XdgActivation:
        return "xdg-activation";
      case FocusReason::ForeignActivation:
        return "foreign-activation";
      }
      return "unknown";
    }
  } // namespace

  void FocusManager::enterKeyboard(wlr_surface* surface, KeyboardGrab grab) {
    m_context.keyboards.enter(surface, grab);
  }

  void FocusManager::focusView(View* view, FocusReason reason) {
    // An open shell panel keeps the keyboard while the pointer passes over windows (focus grab, as on Hyprland); a
    // press outside clears the grab first, so click-to-focus still works.
    if (const FocusGrabManager* grabs = m_context.parts.focusGrabs.get();
        reason == FocusReason::PointerHover && grabs != nullptr && grabs->active()) {
      return;
    }
    if (view == nullptr) {
      return;
    }
    if (m_context.model.session.locked()) {
      if (reason == FocusReason::ForeignActivation) {
        m_unlockFocus = view;
      }
      return;
    }
    // Focus policy (workspace, MRU, reveal) belongs to the window that holds the placement; the keyboard goes to the
    // dialog attached on top of it, if any.
    view = view->placementRoot();
    View* seatTarget = view->inputDelegate();

    if (!seatTarget->acceptsKeyboardFocus()) {
      return;
    }
    // PointerHover gate: reject focus entirely when revealing would exceed the configured max scroll fraction. Must run
    // before any side effects (MRU, seat focus) so an over-limit hover focuses nothing.
    if (reason == FocusReason::PointerHover && view->tiled()) {
      if (Workspace* workspace = view->workspace()) {
        const auto& maxScroll = inputSettings().focus.followsMouseMaxScroll;
        if (maxScroll && workspace->scrollFractionToReveal(view) > *maxScroll) {
          return;
        }
      }
    }

    // Focusing a window shows it.
    if (view->minimized()) {
      view->setMinimized(false);
    }

    if (Workspace* workspace = view->workspace()) {
      if (WorkspaceGroup* group = workspace->group(); group != nullptr && !view->pinned() && !workspace->active()) {
        const char* appId = view->appId() != nullptr ? view->appId() : "";
        // A group without a live output still has to activate; only the log's output name degrades.
        const Output* output = group->output();
        const char* outputName = output != nullptr && output->wlr() != nullptr ? output->wlr()->name : "<none>";
        const std::string_view current =
            group->active() != nullptr ? std::string_view(group->active()->name()) : std::string_view("<none>");
        kLog.debug(
            "workspace switch trigger=focus reason={} app_id='{}' output='{}' from='{}' to='{}'",
            focusReasonName(reason), appId, outputName, Private{current}, Private{workspace->name()}
        );
        group->activate(workspace);
      }
    }
    if (!view->onActiveWorkspace() && !view->pinned()) {
      return;
    }
    if (m_context.model.windows.scratchpads() != nullptr) {
      m_context.model.windows.scratchpads()->noteFocus(view);
    }

    View* previous = View::fromSurface(m_context.above.seat->wlr()->keyboard_state.focused_surface);
    // Read the rule before changing activation: a match.is_focused rule stops matching as soon as focus moves.
    const bool leavingConfinement = previous != nullptr && previous != seatTarget && previous->confinePointer();
    m_context.model.windows.registry().promote(view);
    view->setUrgent(false);
    for (View* dialog = seatTarget; dialog != view; dialog = dialog->attachedTo()) {
      dialog->setUrgent(false);
    }

    if (reason == FocusReason::XdgActivation || reason == FocusReason::ForeignActivation) {
      view->applyDeferredUnfullscreen();
    }

    // Raise is decided once: only follows_mouse may focus without lifting the window. Every other reason (clicks,
    // keybinds, activation, workspace switches, mapping) raises.
    const bool followsPointer = reason == FocusReason::PointerHover || reason == FocusReason::PointerScene;
    const bool raise = !followsPointer || inputSettings().focus.hoverRaises;
    m_lastRaise = raise;
    // A focus choice made after a scene change outranks the pending refocus of the window under the pointer.
    if (reason != FocusReason::PointerScene) {
      m_context.above.cursor->cancelSceneRefocus();
    }
    // Keep workspace focus while exclusive layer-shell holds the seat; refocus applies it later. focus() also returns
    // the seat to a layer that was uncovered by a fullscreen window leaving. Overview owns the seat the same way, but
    // keeps the chrome so card borders track the focused window; the keyboard enter replays when it closes.
    const bool overviewActive = m_context.above.overview != nullptr && m_context.above.overview->active();
    if (LayerSurface* layer = exclusiveKeyboardLayer()) {
      layer->focus();
      m_layerReturn = view;
    } else {
      seatTarget->applySeatFocus(!overviewActive, raise);
      m_layerReturn.reset();
    }
    Workspace* workspace = view->workspace();
    if (workspace != nullptr && (!view->pinned() || workspace->active())) {
      workspace->setFocusedView(view, raise, !followsPointer);
    }
    m_context.model.ports.outputPolicy->refreshOutputPolicies();
    if (overviewActive) {
      m_context.above.overview->onFocusChanged();
    }
    // Pointer presses, compositor grabs, and completed gestures already align focus with their target. Keyboard and
    // activation-driven focus can instead replace the scene beneath a stationary pointer, so let the next eligible
    // hover refresh it once.
    if (!followsPointer
        && reason != FocusReason::PointerPress
        && reason != FocusReason::Grab
        && reason != FocusReason::DragDrop
        && reason != FocusReason::Gesture) {
      if (leavingConfinement) {
        m_context.above.cursor->releaseRuleConfinement(*previous);
      } else {
        m_context.above.cursor->invalidateHoverFocus();
      }
      m_context.above.cursor->bringPointerToGame(*seatTarget);
    }

    // Derive reveal policy from the focus reason.
    if (workspace == nullptr || !view->tiled()) {
      return;
    }
    switch (reason) {
    case FocusReason::Directional:
    case FocusReason::PointerPress:
    case FocusReason::PointerHover:
    case FocusReason::DragDrop:
    case FocusReason::Startup:
    case FocusReason::XdgActivation:
    case FocusReason::ForeignActivation:
      workspace->activateFocusedColumn();
      workspace->markArrange(true);
      break;
    case FocusReason::Grab:
      // No reveal: the grab is about to move/detach the tile; revealing would
      // shift computed grab offsets and cause a visual jump.
      break;
    case FocusReason::Gesture:
      // No reveal: the finger already chose where the strip rests, and a reveal
      // would drag it somewhere else on release.
      break;
    case FocusReason::PointerScene:
      // No reveal: scrolling the strip would put another window under the stationary pointer and focus that one next.
      break;
    }
  }

  void FocusManager::xwaylandHintsChanged(View* view) {
    if (view->mapped()
        && !view->acceptsKeyboardFocus()
        && view->rootSurface() != nullptr
        && m_context.above.seat->wlr()->keyboard_state.focused_surface == view->rootSurface()) {
      clearKeyboardFocus();
      refocus();
    }
  }

  void FocusManager::restoreActivatedViewKeyboardFocus() {
    if (m_context.model.session.locked() || exclusiveKeyboardLayer() != nullptr) {
      return;
    }
    // A pointer drag clears normal pointer focus even when keyboard focus returns to the same activated view. The
    // synthetic motion after release must still get one chance to select the drop target under the cursor.
    m_context.above.cursor->invalidateHoverFocus();
    View* seatFocused = View::fromSurface(m_context.above.seat->wlr()->keyboard_state.focused_surface);
    for (const auto& entry : m_context.model.windows.registry().all()) {
      if (entry->mapped() && entry->activated() && (entry->onActiveWorkspace() || entry->pinned())) {
        if (entry.get() == seatFocused) {
          return;
        }
        focusView(entry.get(), FocusReason::DragDrop);
        return;
      }
    }
  }

  wlr_surface* FocusManager::focusedSurface() const { return seat()->keyboard_state.focused_surface; }

  wlr_seat* FocusManager::seat() const { return m_context.above.seat->wlr(); }

  LayerSurface* FocusManager::exclusiveKeyboardLayer() const {
    LayerSurface* highest = nullptr;
    for (const auto& entry : m_context.model.layerSurfaces.all()) {
      if (entry->exclusiveKeyboard()
          && (highest == nullptr || entry->layerSurface()->current.layer > highest->layerSurface()->current.layer)) {
        highest = entry.get();
      }
    }
    return highest;
  }

  void FocusManager::focusExclusiveLayer() {
    if (LayerSurface* layer = exclusiveKeyboardLayer()) {
      layer->focus();
    }
  }

  bool FocusManager::retainCurrentKeyboardFocus() {
    if (m_context.above.overview != nullptr && m_context.above.overview->active()) {
      return false;
    }

    wlr_surface* focusedSurface = m_context.above.seat->wlr()->keyboard_state.focused_surface;
    if (focusedSurface == nullptr || !focusedSurface->mapped) {
      return false;
    }

    const auto outputIsUsable = [this](Output* output) {
      return output != nullptr
          && output->wlr()->enabled
          && wlr_output_layout_get(m_context.model.screens.layout(), output->wlr()) != nullptr;
    };

    if (View* view = View::fromSurface(focusedSurface)) {
      // A window with a dialog attached hands the keyboard to the dialog instead of keeping it.
      if (!view->mapped()
          || !view->acceptsKeyboardFocus()
          || view->blocked()
          || view->placementRoot()->minimized()
          || (!view->onActiveWorkspace() && !view->pinned())) {
        return false;
      }

      Output* output = nullptr;
      if (ScratchpadManager* scratchpad = m_context.model.windows.scratchpads();
          scratchpad != nullptr && scratchpad->contains(view)) {
        output = scratchpad->outputFor(view);
      } else if (Workspace* workspace = view->workspace(); workspace != nullptr && workspace->group() != nullptr) {
        output = workspace->group()->output();
      } else if (view->pinned()) {
        output = view->currentOutput();
      }
      if (!outputIsUsable(output)) {
        return false;
      }

      // The seat surface is already correct. Refresh only the owner's chrome
      // and stacking so a popup or input grab keeps the exact focused surface.
      view->applySeatFocus(false, m_lastRaise);
      if (Workspace* workspace = view->workspace(); workspace != nullptr && (!view->pinned() || workspace->active())) {
        workspace->setFocusedView(view->placementRoot(), m_lastRaise, false);
      }
      m_context.model.ports.outputPolicy->refreshOutputPolicies();
      return true;
    }

    if (LayerSurface* layer = LayerSurface::fromSurface(focusedSurface);
        layer != nullptr && layer->acceptsKeyboard() && outputIsUsable(layer->output())) {
      // Preserve an on-demand layer and any popup grab it currently owns.
      deactivateViews(nullptr);
      m_context.model.ports.outputPolicy->refreshOutputPolicies();
      return true;
    }
    return false;
  }

  void FocusManager::refocus() {
    if (m_context.model.session.locked()) {
      return;
    }
    if (LayerSurface* layer = exclusiveKeyboardLayer()) {
      wlr_surface* focusedSurface = m_context.above.seat->wlr()->keyboard_state.focused_surface;
      if (focusedSurface != nullptr && focusedSurface->mapped && LayerSurface::fromSurface(focusedSurface) == layer) {
        // Infrastructure changes must not replace this layer's popup with its
        // root surface. Explicit interactions still call focus() directly.
        deactivateViews(nullptr);
        m_context.model.ports.outputPolicy->refreshOutputPolicies();
        return;
      }
      layer->focus();
      return;
    }
    if (retainCurrentKeyboardFocus()) {
      return;
    }
    // Before the pointer's choice: a layer surface that closed did not move the user to another window.
    if (View* view = m_layerReturn.get(); view != nullptr && canTakeBack(*view)) {
      focusView(view, FocusReason::Startup);
      return;
    }
    if (ScratchpadManager* pad = m_context.model.windows.scratchpads();
        pad != nullptr && pad->refocusActive(m_context.model.screens.fromWlr(m_context.model.screens.preferred()))) {
      return;
    }
    // Focus that last sat on a scratchpad still visible on the pointer output
    // returns there, e.g. when an exclusive layer releases the seat.
    if (ScratchpadManager* pad = m_context.model.windows.scratchpads()) {
      if (View* view = pad->focusedOn(m_context.model.screens.fromWlr(m_context.model.screens.preferred()))) {
        focusView(view, FocusReason::Startup);
        return;
      }
    }
    refocusFallback(nullptr);
  }

  void FocusManager::layerTakesSeat() {
    wlr_surface* focused = m_context.above.seat->wlr()->keyboard_state.focused_surface;
    if (View* view = View::fromSurface(focused)) {
      m_layerReturn = view;
    } else if (focused == nullptr) {
      m_layerReturn.reset();
    }
  }

  bool FocusManager::canTakeBack(View& view) {
    return view.mapped()
        && !view.minimized()
        && (view.onActiveWorkspace() || view.pinned())
        && view.inputDelegate()->acceptsKeyboardFocus();
  }

  void FocusManager::refocusAfterUnplug() {
    const auto focused = [this] {
      return View::fromSurface(m_context.above.seat->wlr()->keyboard_state.focused_surface);
    };
    View* before = focused();
    refocus();
    View* after = focused();
    if (before != nullptr && before != after) {
      m_unpluggedFocus = before;
      m_unplugStandIn = after;
    }
  }

  void FocusManager::refocusAfterReplug() {
    refocus();
    View* view = m_unpluggedFocus.get();
    if (view == nullptr) {
      return;
    }
    if (View::fromSurface(m_context.above.seat->wlr()->keyboard_state.focused_surface) != m_unplugStandIn.get()) {
      m_unpluggedFocus.reset();
      return;
    }
    if (view->mapped() && view->onActiveWorkspace()) {
      m_unpluggedFocus.reset();
      focusView(view, FocusReason::Startup);
    }
  }

  void FocusManager::refocus(Output* preferred) {
    // If a scratchpad is open and it already has focus, don't steal it.
    auto surface = m_context.above.seat->wlr()->keyboard_state.focused_surface;
    auto focused = View::fromSurface(surface);
    auto pad = m_context.model.windows.scratchpads();
    if (preferred != nullptr
        && surface != nullptr
        && surface->mapped
        && focused != nullptr
        && focused->mapped()
        && focused->onActiveWorkspace()
        && pad != nullptr
        && pad->contains(focused)
        && pad->outputFor(focused) == preferred) {
      return;
    }
    Output* scratchpadOutput =
        preferred != nullptr ? preferred : m_context.model.screens.fromWlr(m_context.model.screens.preferred());
    if (pad != nullptr && pad->refocusActive(scratchpadOutput)) {
      return;
    }
    selectOn(preferred);
  }

  void FocusManager::refocusExplicit(Output* preferred) {
    // The user chose a place: a layer surface that closes later does not take them back.
    m_layerReturn.reset();
    selectOn(preferred);
  }

  void FocusManager::selectOn(Output* preferred) {
    if (m_context.model.session.locked()) {
      return;
    }
    if (ScratchpadManager* pad = m_context.model.windows.scratchpads()) {
      pad->deactivateOn(
          preferred != nullptr ? preferred : m_context.model.screens.fromWlr(m_context.model.screens.preferred())
      );
    }
    if (LayerSurface* layer = exclusiveKeyboardLayer()) {
      layer->focus();
      return;
    }

    refocusFallback(preferred);
  }

  void FocusManager::refocusFallback(Output* preferred) {
    const auto focusMappedOn = [this](Output* output) -> bool {
      if (output == nullptr || output->workspaceGroup() == nullptr) {
        return false;
      }
      Workspace* workspace = output->workspaceGroup()->active();
      if (workspace == nullptr) {
        return false;
      }
      if (View* focused = workspace->focusedView()) {
        if (focused->mapped()
            && focused->onActiveWorkspace()
            && !focused->minimized()
            && focused->inputDelegate()->acceptsKeyboardFocus()) {
          focusView(focused, FocusReason::Startup);
          return true;
        }
      }
      for (const auto& entry : m_context.model.windows.registry().placementRoots()) {
        if (entry->mapped()
            && !entry->minimized()
            && entry->workspace() == workspace
            && entry->inputDelegate()->acceptsKeyboardFocus()) {
          focusView(entry.get(), FocusReason::Startup);
          return true;
        }
      }
      return false;
    };

    if (preferred != nullptr) {
      if (focusMappedOn(preferred)) {
        return;
      }
      // Empty workspace on this output: clear focus instead of highlighting another display.
      clearKeyboardFocus();
      return;
    }

    Output* underCursor = m_context.model.screens.fromWlr(m_context.model.screens.preferred());
    if (focusMappedOn(underCursor)) {
      return;
    }
    // Stay on the pointer's output: never steal focus onto another display when
    // this one has no mapped window (closing the last window on DP-1, empty WS, …).
    clearKeyboardFocus();
  }

  void FocusManager::deactivateViews(View* except) {
    for (const auto& entry : m_context.model.windows.registry().all()) {
      if (entry.get() == except || !entry->mapped()) {
        continue;
      }
      if (entry->scheduledActivated()) {
        entry->setActivatedState(false);
      }
      entry->setBorderFocused(false);
      entry->setForeignActivated(false);
    }
  }

  void FocusManager::clearKeyboardFocus() {
    m_layerReturn.reset();
    deactivateViews(nullptr);
    wlr_seat* seat = m_context.above.seat->wlr();
    // Overview and other compositor-owned states must not leave an xdg popup
    // grab intercepting both this clear and the later focus restoration. Keep
    // an active data-device drag intact because its completion performs an
    // explicit focus replay.
    if (seat->drag == nullptr && wlr_seat_keyboard_has_grab(seat)) {
      wlr_seat_keyboard_end_grab(seat);
    }
    m_context.keyboards.clearFocus();
    m_context.model.ports.outputPolicy->refreshOutputPolicies();
  }

  void FocusManager::clearNormalFocus() {
    // A lock takes the whole seat, so the pointer goes too. Everything else is
    // the same teardown as clearKeyboardFocus.
    m_context.above.cursor->clearPointerFocusOverridingGrab();
    clearKeyboardFocus();
  }

  View* FocusManager::takeUnlockFocus() {
    View* view = m_unlockFocus.get();
    m_unlockFocus.reset();
    return view;
  }

  std::optional<SsdFrameHit> FocusManager::ssdFrameAt(double lx, double ly) const {
    if (m_context.model.session.locked())
      return std::nullopt;
    const View* carried = m_context.above.cursor->toplevelDragView();
    double sx = 0;
    double sy = 0;
    wlr_scene_node* node = wlr_scene_node_at_excluding(
        &m_context.model.layers.scene()->tree.node, lx, ly, &sx, &sy,
        carried != nullptr ? &carried->sceneTree()->node : nullptr
    );
    if (node == nullptr)
      return std::nullopt;
    for (wlr_scene_tree* tree = node->parent; tree != nullptr; tree = tree->node.parent) {
      SceneNode* tag = sceneNodeFrom(tree->node.data);
      if (tag == nullptr)
        continue;
      if (tag->kind != SceneNodeKind::View)
        return std::nullopt;
      auto* view = static_cast<View*>(tag);
      if (!view->mapped()
          || (!view->pinned() && !view->onActiveWorkspace())
          || view->ssdFrame() == nullptr
          || !view->ssdFrame()->contains(node))
        return std::nullopt;
      const auto point = view->ssdFramePointAt(lx, ly);
      if (point.part == SsdFramePart::None)
        return std::nullopt;
      return SsdFrameHit{view, point.part, point.edges};
    }
    return std::nullopt;
  }

  View*
  FocusManager::viewAt(double lx, double ly, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer) {
    *surface = nullptr;
    LayerSurface* hitLayer = nullptr;
    View* view = sceneViewAt(lx, ly, surface, sx, sy, &hitLayer);
    if (layer != nullptr) {
      *layer = hitLayer;
    }
    // Background and bottom layers (wallpaper, desktop icons) sit under the gap too; they must not block the edge probe.
    const bool belowWindows = hitLayer != nullptr && hitLayer->layerSurface()->current.layer < ZWLR_LAYER_SHELL_V1_LAYER_TOP;
    if (view != nullptr
        || (*surface != nullptr && !belowWindows)
        || m_context.model.session.locked()
        || (m_context.above.overview != nullptr && m_context.above.overview->active())
        || ssdFrameAt(lx, ly).has_value()) {
      return view;
    }
    // A point in the layout gap between a usable-area edge and a window probes again just inside the edge pad, so a
    // pointer pushed against the screen edge reaches the window there (auto-hide sidebars, edge scrolling).
    Output* output = m_context.model.screens.at(lx, ly);
    if (output == nullptr || output->workspaceGroup() == nullptr || output->workspaceGroup()->active() == nullptr) {
      return nullptr;
    }
    const ResolvedLayoutConfig& layout = output->workspaceGroup()->active()->layoutConfig();
    const wlr_box usable = output->usableArea();
    const wlr_box inside = applyLayoutStruts(usable, layout.struts);
    const double left = inside.x + layout.edgePad;
    const double right = inside.x + inside.width - layout.edgePad;
    const double top = inside.y + layout.edgePad;
    const double bottom = inside.y + inside.height - layout.edgePad;
    double px = lx;
    double py = ly;
    if (lx >= usable.x && lx < left) {
      px = left + 0.5;
    } else if (lx < usable.x + usable.width && lx >= right) {
      px = right - 0.5;
    }
    if (ly >= usable.y && ly < top) {
      py = top + 0.5;
    } else if (ly < usable.y + usable.height && ly >= bottom) {
      py = bottom - 0.5;
    }
    if (px == lx && py == ly) {
      return nullptr;
    }
    wlr_surface* edgeSurface = nullptr;
    LayerSurface* edgeLayer = nullptr;
    double edgeSx = 0;
    double edgeSy = 0;
    View* edgeView = sceneViewAt(px, py, &edgeSurface, &edgeSx, &edgeSy, &edgeLayer);
    if (edgeView == nullptr || edgeLayer != nullptr || edgeSurface == nullptr) {
      return nullptr;
    }
    *surface = edgeSurface;
    *sx = edgeSx;
    *sy = edgeSy;
    if (layer != nullptr) {
      *layer = nullptr;
    }
    return edgeView;
  }

  View* FocusManager::sceneViewAt(
      double lx, double ly, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer
  ) {
    if (layer != nullptr) {
      *layer = nullptr;
    }

    const View* carried = m_context.above.cursor->toplevelDragView();
    wlr_scene_node* node = wlr_scene_node_at_excluding(
        &m_context.model.layers.scene()->tree.node, lx, ly, sx, sy,
        carried != nullptr ? &carried->sceneTree()->node : nullptr
    );
    if (node == nullptr || node->type != WLR_SCENE_NODE_BUFFER) {
      return nullptr;
    }

    wlr_scene_buffer* sceneBuffer = wlr_scene_buffer_from_node(node);
    wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(sceneBuffer);
    if (sceneSurface == nullptr) {
      return nullptr;
    }

    *surface = sceneSurface->surface;
    wlr_scene_tree* tree = node->parent;
    SceneNode* sceneNode = nullptr;
    while (tree != nullptr && (sceneNode = sceneNodeFrom(tree->node.data)) == nullptr) {
      tree = tree->node.parent;
    }
    if (sceneNode == nullptr) {
      return nullptr;
    }

    if (sceneNode->kind == SceneNodeKind::LockSurface) {
      return nullptr;
    }
    if (m_context.model.session.locked()) {
      *surface = nullptr;
      return nullptr;
    }
    if (sceneNode->kind == SceneNodeKind::LayerSurface) {
      if (layer != nullptr) {
        *layer = static_cast<LayerSurface*>(sceneNode);
      }
      return nullptr;
    }
    auto* view = static_cast<View*>(sceneNode);
    // Workspace transitions and scratchpad fade-outs keep an inactive view's scene enabled until the animation
    // finishes. They are visual snapshots, not interactive windows.
    if (!view->pinned() && !view->onActiveWorkspace()) {
      *surface = nullptr;
      return nullptr;
    }
    // A window with a dialog attached gets no pointer, the way it gets no keyboard. The view is still reported so a
    // press on it focuses the dialog and a Mod-drag moves it.
    if (view->blocked()) {
      *surface = nullptr;
    }
    return view;
  }

  Workspace* activeWorkspace(const PolicyContext& context) {
    Output* output = context.model.screens.fromWlr(context.model.screens.preferred());
    if (output == nullptr || output->workspaceGroup() == nullptr) {
      return nullptr;
    }
    return output->workspaceGroup()->active();
  }

  View* seatFocusedWindow(const PolicyContext& context) {
    return View::fromSurface(context.above.seat->wlr()->keyboard_state.focused_surface);
  }

  View* focusedScratchpadWindow(const PolicyContext& context) {
    View* view = seatFocusedWindow(context);
    ScratchpadManager* scratchpad = context.model.windows.scratchpads();
    return view != nullptr && scratchpad != nullptr && scratchpad->contains(view) ? view : nullptr;
  }

  bool scratchpadHoldsFocus(const PolicyContext& context) {
    if (focusedScratchpadWindow(context) != nullptr) {
      return true;
    }
    ScratchpadManager* scratchpad = context.model.windows.scratchpads();
    return seatFocusedWindow(context) == nullptr
        && scratchpad != nullptr
        && !scratchpad->activeOn(context.model.screens.fromWlr(context.model.screens.preferred())).empty();
  }

  View* focusedWindow(const PolicyContext& context) {
    // Windows that do not show take no action, also one that kept the keyboard under the widget editor.
    if (context.model.layers.desktopAlone()) {
      return nullptr;
    }
    if (View* view = seatFocusedWindow(context)) {
      return view;
    }
    if (scratchpadHoldsFocus(context)) {
      return nullptr;
    }
    Workspace* workspace = activeWorkspace(context);
    return workspace != nullptr ? workspace->focusedView() : nullptr;
  }

} // namespace andromeda
