#include "workspace/workspace.h"

#include "config/config.h"
#include "config/resolve.h"
#include "config/store.h"
#include "core/animation_loop.h"
#include "core/log.h"
#include "core/session_state.h"
#include "layout/create_layout.h"
#include "layout/dwindle.h"
#include "layout/master.h"
#include "layout/scrolling.h"
#include "model/activity_port.h"
#include "model/focus_port.h"
#include "model/model_context.h"
#include "model/model_events.h"
#include "model/overlay_port.h"
#include "model/overview_port.h"
#include "model/pointer_port.h"
#include "output/output.h"
#include "output/screens.h"
#include "scene/effect_registry.h"
#include "scene/scene_layers.h"
#include "settings/identity.h"
#include "surface/client_protocols.h"
#include "view/close_snapshots.h"
#include "view/floating.h"
#include "view/registry.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "view/windows.h"
#include "workspace/scratchpad.h"
// clang-format off
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <iterator>
#include <limits>
#include <ranges>
#include <utility>
#include "scene/update_batch.h"
#include "wlr.h"
// clang-format on

extern "C" {
#include <andromedafx/render/effect.h>
}

namespace andromeda {

  namespace {
    constexpr Logger kLog("workspace");

    // Longest windows_resize.wait_for_redraw holds a reflow for its clients before it switches without them.
    constexpr double kRedrawWaitMs = 150.0;

    constexpr uint32_t kWorkspaceCaps = EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_ACTIVATE
        | EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_DEACTIVATE;

    constexpr uint32_t kGroupCaps = EXT_WORKSPACE_GROUP_HANDLE_V1_GROUP_CAPABILITIES_CREATE_WORKSPACE;

    // The bridge between the layout's opaque View identity and the client state it needs to size that view. Workspace
    // owns both sides, so it owns the lookup; layout/ stays free of view/ and its geometry stays testable.
    LayoutConstraints viewLayoutConstraints(const View* view) {
      const SizeHints hints = view != nullptr ? view->sizeHints() : SizeHints{};
      const int titleBar = view != nullptr ? view->titleBarHeight() : 0;
      return {
          .minWidth = hints.minWidth,
          .minHeight = hints.minHeight + titleBar,
          .maxWidth = hints.maxWidth,
          .maxHeight = hints.maxHeight > 0 ? hints.maxHeight + titleBar : 0,
          .fullscreen = view != nullptr && view->layoutFullscreen(),
          .maximizedToEdges = view != nullptr && view->maximizedToEdges(),
      };
    }

    struct NamedScrollingColumnPlacement {
      size_t column = 0;
      int row = 0;
    };

    std::optional<NamedScrollingColumnPlacement> namedScrollingColumnPlacement(
        const ScrollingLayout& layout, const View* joining, std::string_view name, std::optional<int> order
    ) {
      if (name.empty()) {
        return std::nullopt;
      }
      const auto& columns = layout.columns();
      for (size_t columnIndex = 0; columnIndex < columns.size(); ++columnIndex) {
        const Column& column = columns[columnIndex];
        const auto anchor = std::ranges::find_if(column.views, [&](const View* existing) {
          return existing != joining
              && existing->namedScrollingColumnName()
              && *existing->namedScrollingColumnName() == name;
        });
        if (anchor == column.views.end()) {
          continue;
        }

        const auto before = order
            ? std::ranges::find_if(
                  column.views,
                  [&](const View* existing) {
                    const std::optional<int> existingOrder = existing->namedScrollingColumnOrder();
                    return existing != joining
                        && existing->namedScrollingColumnName()
                        && *existing->namedScrollingColumnName() == name
                        && (!existingOrder || *existingOrder > *order);
                  }
              )
            : column.views.end();
        return NamedScrollingColumnPlacement{
            .column = columnIndex,
            .row = static_cast<int>(std::distance(column.views.begin(), before)),
        };
      }
      return std::nullopt;
    }

    // Ordered members join the tab group at their insertion row, including either boundary.
    void joinNamedScrollingColumn(ScrollingLayout& layout, View* view, const NamedScrollingColumnPlacement& placement) {
      const auto column = static_cast<int>(placement.column);
      const Column& lane = layout.columns()[placement.column];
      const auto row = static_cast<size_t>(placement.row);
      const TabGroup* group = lane.tabs.groupAt(row);
      if (group == nullptr && row > 0) {
        group = lane.tabs.groupAt(row - 1);
      }
      const View* member = group != nullptr ? lane.views[group->active] : nullptr;
      if (member == nullptr || !layout.insertTab(view, column, placement.row, member)) {
        layout.insertViewIntoColumn(view, column, placement.row);
      }
    }

    // Whether a window shares its workspace with the others, which is what `match.is_only_window` measures. A pinned
    // window floats above the workspace rather than on it, and a scratchpad window has already left it, so neither
    // counts as company.
    bool sharesWorkspace(const View* view) { return view != nullptr && view->mapped() && !view->pinned(); }

    // The sole non-empty column, or null while the layout holds no column or more than one.
    const Column* onlyTiledColumn(const Layout& layout) {
      const Column* only = nullptr;
      for (const Column& column : layout.columns()) {
        if (column.views.empty()) {
          continue;
        }
        if (only != nullptr) {
          return nullptr;
        }
        only = &column;
      }
      return only;
    }

    // The column whose members are alone together; master and dwindle only match their sole tiled window.
    const Column* aloneColumn(const Layout& layout) {
      const Column* only = onlyTiledColumn(layout);
      if (only == nullptr) {
        return nullptr;
      }
      if (layout.mode() != LayoutMode::Scrolling && only->views.size() > 1) {
        return nullptr;
      }
      return only;
    }

    ResolvedLayoutConfig displacedWorkspaceLayout(const DisplacedWorkspace& origin) {
      ResolvedLayoutConfig layout = origin.workspaceNamed
          ? resolveWorkspaceLayout(config(), origin.identity(), origin.workspaceName, origin.workspaceIndex)
          : resolveUnnamedWorkspaceLayout(config(), origin.identity(), origin.workspaceIndex);
      if (origin.configGeneration == configStore().generation() && origin.layoutModeOverride) {
        layout.mode = *origin.layoutModeOverride;
      }
      return layout;
    }

    ResolvedLayoutConfig workspaceLayout(const Workspace& workspace, size_t index) {
      if (const auto& origin = workspace.displacedWorkspace()) {
        return displacedWorkspaceLayout(*origin);
      }
      const OutputIdentity identity = workspace.group()->output()->identity();
      return workspace.named() ? resolveWorkspaceLayout(config(), identity, workspace.name(), index)
                               : resolveUnnamedWorkspaceLayout(config(), identity, index);
    }
  } // namespace

  Workspace::Workspace(
      WorkspaceGroup& group, wlr_ext_workspace_handle_v1* handle, std::string id, std::string name, size_t index,
      bool named, ResolvedLayoutConfig layoutConfig
  )
      : m_group(&group), m_handle(handle), m_id(std::move(id)), m_name(std::move(name)), m_index(index), m_named(named),
        m_layout(createLayout(layoutConfig.mode)), m_layoutConfig(std::move(layoutConfig)),
        m_layoutMode(m_layoutConfig.mode) {
    m_launchAnchor->workspace = this;
    m_layout->setConfig(&m_layoutConfig);
    m_layout->setConstraints(&viewLayoutConstraints);
    m_handle->data = this;
    wlr_ext_workspace_handle_v1_set_group(m_handle, m_group->handle());
    wlr_ext_workspace_handle_v1_set_name(m_handle, m_name.c_str());
    const uint32_t coords[1] = {static_cast<uint32_t>(m_index)};
    wlr_ext_workspace_handle_v1_set_coordinates(m_handle, coords, 1);
    m_tree = wlr_scene_tree_create(m_group->output()->viewRoot());
    // Focus raises only within a layer: floating views can never fall below tiles. Tiles lend their shadows to the
    // layer under all of them, so a tile never shadows the tile beside it; every other window keeps its own.
    m_tileShadowLayer = wlr_scene_tree_create(m_tree);
    m_tiledLayer = wlr_scene_tree_create(m_tree);
    m_floatingLayer = wlr_scene_tree_create(m_tree);
    m_fullscreenTree = wlr_scene_tree_create(m_group->output()->fullscreenRoot());
  }

  Workspace::~Workspace() {
    invalidateRefs();
    m_launchAnchor->workspace = nullptr;
    // Windows leaving with the workspace are no longer anyone's tabs.
    m_tabs.releaseAll();
    discardCloseSnapshots();
    endLayoutMotion();
    for (View* view : m_views) {
      view->cancelPositionAnimation();
      const bool fs = view->currentFullscreen() || view->scheduledFullscreen();
      view->setSceneParent(fs ? m_group->model().layers.fullscreen() : m_group->model().layers.windows());
      view->detachWorkspace();
    }
    m_views.clear();
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
      m_tree = nullptr;
      m_tileShadowLayer = nullptr;
      m_tiledLayer = nullptr;
      m_floatingLayer = nullptr;
    }
    if (m_fullscreenTree != nullptr) {
      wlr_scene_node_destroy(&m_fullscreenTree->node);
      m_fullscreenTree = nullptr;
    }
    if (m_handle != nullptr) {
      if (m_handle->data == this) {
        m_handle->data = nullptr;
      }
      wlr_ext_workspace_handle_v1_destroy(m_handle);
      m_handle = nullptr;
    }
  }

  void Workspace::invalidateLaunchReservations() {
    m_launchAnchor->workspace = nullptr;
    m_launchAnchor = std::make_shared<WorkspaceLaunchAnchor>();
    m_launchAnchor->workspace = this;
  }

  ScrollingLayout* Workspace::scrollingLayout() {
    return m_layoutMode == LayoutMode::Scrolling ? static_cast<ScrollingLayout*>(m_layout.get()) : nullptr;
  }

  DwindleLayout* Workspace::dwindleLayout() {
    return m_layoutMode == LayoutMode::Dwindle ? static_cast<DwindleLayout*>(m_layout.get()) : nullptr;
  }

  MasterStackLayout* Workspace::masterLayout() {
    return m_layoutMode == LayoutMode::Master ? dynamic_cast<MasterStackLayout*>(m_layout.get()) : nullptr;
  }

  const ScrollingLayout* Workspace::scrollingLayout() const {
    return m_layoutMode == LayoutMode::Scrolling ? static_cast<const ScrollingLayout*>(m_layout.get()) : nullptr;
  }

  bool Workspace::scrollingVertical() const {
    return scrollingLayout() != nullptr && m_layoutConfig.scrolling.direction == ScrollingDirection::Vertical;
  }

  void Workspace::setActive(bool active) {
    if (m_active == active) {
      return;
    }
    m_active = active;
    m_activationEpoch.advance();
    if (!active) {
      m_group->model().ports.overlay->dismissSnapChrome();
    }
    wlr_ext_workspace_handle_v1_set_active(m_handle, active);
    applyVisibility();
    syncCloseSnapshots();
    if (active) {
      markArrange(false);
      m_group->output()->updateVrr();
      m_group->output()->updateHdr();
      if (ScratchpadManager* scratchpad = m_group->model().windows.scratchpads()) {
        scratchpad->syncStacking(m_group->output());
      }
    }
    m_group->model().ports.events->workspacesChanged();
  }

  void Workspace::updateUrgent() {
    const bool urgent = std::ranges::any_of(m_views, [](const View* view) { return view->wantsAttention(); });
    wlr_ext_workspace_handle_v1_set_urgent(m_handle, urgent);
    m_group->model().ports.events->workspacesChanged();
  }

  void Workspace::setFocusedView(View* view, bool raise, bool settleLayers) {
    if (view == nullptr || view->workspace() == this) {
      if (m_focusedView != view) {
        View* previous = m_focusedView;
        m_focusedView = view;
        m_group->model().ports.events->workspacesChanged();
        if (previous != nullptr && previous->workspace() == this) {
          previous->syncTransientSceneParent();
        }
      }
      if (view == nullptr) {
        m_floatingLayerActive = false;
      } else if (!view->pinned()) {
        if (view->floating() && !view->scheduledFullscreen()) {
          m_floatingLayerActive = true;
        } else if (settleLayers) {
          m_floatingLayerActive = false;
        }
      }
      if (view != nullptr && view->floating() && raise) {
        std::erase(m_floatingStack, view);
        m_floatingStack.push_back(view);
      }
      if (raise) {
        restackFloatingViews();
      } else {
        // Focus without raise must not reorder the scene, but the floating layer still follows the layer state
        // above, or a hover would hide floats a fullscreen window is sitting under.
        syncFloatingLayer();
        raiseFloatingLayer();
      }
      // Whatever focused a tab, a click on its bar, a keybind, activation, or IPC, puts that tab on show.
      m_tabs.focusChanged(view);
    }
  }

  void Workspace::syncFloatingStack(View* view) {
    if (view == nullptr || view->workspace() != this) {
      return;
    }
    if (view == m_focusedView && !view->pinned()) {
      m_floatingLayerActive = view->floating() && !view->scheduledFullscreen();
    }
    if (view->floating()) {
      if (std::ranges::find(m_floatingStack, view) == m_floatingStack.end()) {
        m_floatingStack.push_back(view);
      }
    } else {
      std::erase(m_floatingStack, view);
    }
    restackFloatingViews();
  }

  bool Workspace::floatingLayerRaised() const {
    return m_floatingLayer != nullptr && m_floatingLayer->node.parent == m_fullscreenTree;
  }

  bool Workspace::liftedAboveFullscreen(const View* view) const {
    if (view != m_focusedView || !view->tiled() || view->scheduledFullscreen()) {
      return false;
    }
    if (std::ranges::any_of(m_views, [](const View* member) {
          return member->mapped() && member->floating() && !member->pinned() && member->scheduledFullscreen();
        })) {
      return true;
    }
    if (m_layoutMode != LayoutMode::Scrolling) {
      return false;
    }
    const int column = m_layout->columnOf(view);
    return column >= 0
        && std::ranges::any_of(m_layout->columns()[static_cast<size_t>(column)].views, [](const View* member) {
             return member->mapped() && member->scheduledFullscreen();
           });
  }

  void Workspace::syncFloatingLayer() {
    if (m_floatingLayerActive && std::ranges::none_of(m_views, [](const View* view) {
          return view->mapped() && view->floating() && !view->pinned() && !view->scheduledFullscreen();
        })) {
      // A hover may leave the floating layer raised after tiled focus returns. Once it empties, a later arrival
      // must establish floating focus itself rather than inherit the previous floating episode.
      m_floatingLayerActive = false;
    }
    const bool fullscreen = std::ranges::any_of(m_views, [](const View* view) {
      return view->mapped() && !view->pinned() && view->scheduledFullscreen();
    });
    wlr_scene_tree* target = m_floatingLayerActive && fullscreen ? m_fullscreenTree : m_tree;
    if (m_floatingLayer->node.parent != target) {
      // Both workspace roots carry the same slide offset and output clip.
      wlr_scene_node_reparent(&m_floatingLayer->node, target);
    }
  }

  void Workspace::raiseFloatingLayer() {
    if (floatingLayerRaised()) {
      wlr_scene_node_raise_to_top(&m_floatingLayer->node);
    }
  }

  void Workspace::restackFloatingViews() {
    syncFloatingLayer();
    for (View* view : m_floatingStack) {
      if (view != nullptr && view->workspace() == this && view->floating()) {
        view->raiseToTop();
      }
    }
    if (m_focusedView != nullptr && liftedAboveFullscreen(m_focusedView)) {
      m_focusedView->raiseToTop();
    }
    raiseFloatingLayer();
  }

  void Workspace::addView(View* view, bool attachToLayout, LayoutAttachOrigin origin) {
    if (view == nullptr || std::ranges::find(m_views, view) != m_views.end()) {
      return;
    }
    m_views.push_back(view);
    // Occupancy and the window count are part of the IPC workspace listing, so every membership change pushes an event,
    // even on a static output, where reconciliation never adds or removes a workspace.
    m_group->model().ports.events->workspacesChanged();
    updateUrgent();
    const bool fs = view->currentFullscreen() || view->scheduledFullscreen();
    if (view->pinned()) {
      // Cross-output moves have to rehome the pinned view onto the new output's clipped roots.
      view->restorePinnedSceneParent();
    } else {
      view->setSceneParent(fs ? m_fullscreenTree : viewLayer(view->tiled()));
    }
    syncFloatingStack(view);
    applyVisibility();
    if (attachToLayout || m_layoutMode == LayoutMode::Floating) {
      layoutAttach(view, std::nullopt, std::nullopt, origin);
    }
    if (attachToLayout
        && m_layoutMode != LayoutMode::Floating
        && view->layoutFloated()
        && view->floating()
        && !view->pinned()) {
      view->setFloating(false, false);
    }
    // A float joins no layout, so nothing below would mark the workspace for a pass; occupancy questions need one.
    markArrange();
    m_group->reconcileDynamic();
    view->refreshStateRuleEffects();
  }

  View* Workspace::removeView(View* view, bool reconcile) {
    if (view == nullptr) {
      return nullptr;
    }
    if (!view->pinned()) {
      const bool fs = view->currentFullscreen() || view->scheduledFullscreen();
      view->setSceneParent(fs ? m_group->model().layers.fullscreen() : m_group->model().layers.windows());
    }
    const bool focusedHere = m_focusedView == view;
    View* replacement = focusedHere ? focusReplacementForRemoval(view) : nullptr;
    if (focusedHere) {
      // detachFromLayout() judges the survivor once the column is gone, so the note and the new focus land first.
      noteRemovalOfFocusedColumn(m_layout->columnOf(view));
      m_focusedView = replacement;
      m_group->model().ports.events->workspacesChanged();
    }
    detachFromLayout(view);
    if (std::erase(m_views, view) > 0) {
      m_group->model().ports.events->workspacesChanged();
    }
    // Drop the cached holders, so a replacement window is still noticed as new.
    std::erase(m_lastAloneViews, view);
    if (view == m_lastOnlyWindowView) {
      m_lastOnlyWindowView = nullptr;
    }
    if (m_showDesktopFocus == view) {
      m_showDesktopFocus = nullptr;
    }
    updateUrgent();
    std::erase(m_floatingStack, view);
    std::erase(m_switchViews, view);
    if (focusedHere) {
      setFocusedView(replacement);
    } else {
      restackFloatingViews();
    }

    // Re-anchor the strip on whatever is focused now, the way every other focus-moving operation does. Fitting the
    // survivor prevents the old scroll offset from leaving it cut off at the left edge while empty space opens on the
    // right.
    ensureFocusedVisible();
    markArrange();
    if (reconcile) {
      m_group->reconcileDynamic();
    }
    return replacement;
  }

  int Workspace::layoutAttachIndex(const View* view) const {
    int focusedColumn = m_layout->columnOf(m_focusedView);
    if (focusedColumn < 0 && m_group != nullptr) {
      for (const auto& entry : m_group->model().windows.registry().placementRoots()) {
        View* candidate = entry.get();
        if (candidate != view && candidate->mapped() && candidate->tiled() && candidate->workspace() == this) {
          focusedColumn = m_layout->columnOf(candidate);
          if (focusedColumn >= 0) {
            break;
          }
        }
      }
    }
    return focusedColumn >= 0 ? focusedColumn + 1 : static_cast<int>(m_layout->columns().size());
  }

  bool Workspace::isOnlyTiledView(const View* view) const {
    for (const Column& column : m_layout->columns()) {
      for (View* member : column.views) {
        if (member != view) {
          return false;
        }
      }
    }
    return true;
  }

  bool Workspace::isAloneInLayout(const View* view) const {
    const Column* only = aloneColumn(*m_layout);
    return only != nullptr && std::ranges::find(only->views, view) != only->views.end();
  }

  bool Workspace::wouldBeAloneInLayout(
      const View* view, std::string_view namedScrollingColumn, std::optional<int> order
  ) const {
    const Column* only = aloneColumn(*m_layout);
    if (only == nullptr) {
      // No column yet: the view starts the only one. More than one column means it cannot become alone.
      return std::ranges::none_of(m_layout->columns(), [](const Column& column) { return !column.views.empty(); });
    }
    if (std::ranges::find(only->views, view) != only->views.end()) {
      return true;
    }
    const ScrollingLayout* scrolling = scrollingLayout();
    if (scrolling == nullptr || namedScrollingColumn.empty()) {
      return false;
    }
    const std::optional<NamedScrollingColumnPlacement> placement =
        namedScrollingColumnPlacement(*scrolling, view, namedScrollingColumn, order);
    const auto index = static_cast<size_t>(only - m_layout->columns().data());
    return placement.has_value() && placement->column == index;
  }

  bool Workspace::isOnlyVisibleView(const View* view) const {
    // A window that does not count as company cannot be the only one either.
    if (!sharesWorkspace(view)) {
      return false;
    }
    for (View* other : m_views) {
      if (other != view && sharesWorkspace(other)) {
        return false;
      }
    }
    return true;
  }

  void Workspace::exitFullscreenForIncomingView(const View* joining) {
    const FullscreenExitScope scope = m_layoutConfig.newExitsFullscreen;
    // The scope picks which kinds of arriving window are allowed to displace a fullscreen one; a joining window is
    // classified the way it will live on the workspace (pinned wins over floating over tiled).
    const auto joiningBit = static_cast<uint8_t>(
        joining->pinned()      ? FullscreenExitScope::Pinned
            : joining->tiled() ? FullscreenExitScope::Tiled
                               : FullscreenExitScope::Floating
    );
    // A tiled arrival on a scrolling workspace opens beside the fullscreen column and the strip scrolls to it.
    if ((static_cast<uint8_t>(scope) & joiningBit) == 0
        || (m_layoutMode == LayoutMode::Scrolling && joiningBit == static_cast<uint8_t>(FullscreenExitScope::Tiled))) {
      return;
    }
    for (View* other : m_views) {
      if (other != joining && other->layoutFullscreen()) {
        other->setFullscreen(false);
      }
    }
  }

  void Workspace::layoutAttach(
      View* view, std::optional<double> initialExtent, std::optional<int> initialExtentPx, LayoutAttachOrigin origin
  ) {
    // A minimized tile stays out of the layout until it is restored.
    if (view == nullptr || !view->mapped() || !view->tiled() || view->minimized() || m_layout->columnOf(view) >= 0) {
      return;
    }
    if (m_layoutMode == LayoutMode::Floating) {
      if (origin == LayoutAttachOrigin::OpeningView) {
        view->adoptLayoutFloat();
      } else {
        view->floatForLayout();
      }
      if (origin == LayoutAttachOrigin::OpeningView || origin == LayoutAttachOrigin::MovedView) {
        exitFullscreenForIncomingView(view);
      }
      return;
    }
    const bool arriving = origin == LayoutAttachOrigin::OpeningView || origin == LayoutAttachOrigin::MovedView;
    if (arriving) {
      exitFullscreenForIncomingView(view);
    }
    ScrollingLayout* scrolling = scrollingLayout();
    if (arriving && scrolling == nullptr) {
      // The strip can scroll to a new tile; elsewhere a maximized tile would stay behind it, covering the others.
      for (View* other : m_views) {
        if (other != view && other->mapped() && other->tiled() && other->maximizedToEdges()) {
          other->setMaximizedToEdges(false);
        }
      }
    }
    const std::optional<std::string>& name = view->namedScrollingColumnName();
    const std::optional<NamedScrollingColumnPlacement> placement = scrolling != nullptr && name
        ? namedScrollingColumnPlacement(*scrolling, view, *name, view->namedScrollingColumnOrder())
        : std::nullopt;
    view->m_columnClaim.ownsExtent = scrolling != nullptr && name.has_value() && !placement;
    if (placement) {
      joinNamedScrollingColumn(*scrolling, view, *placement);
    } else if (DwindleLayout* dwindle = dwindleLayout(); dwindle != nullptr && m_layoutConfig.dwindle.newTowardCursor) {
      // The pointer only means something here while it is over this workspace as shown on its output.
      Output* output = m_group != nullptr ? m_group->output() : nullptr;
      const auto pointer = m_group != nullptr ? m_group->model().ports.pointer->position() : std::nullopt;
      if (m_active
          && output != nullptr
          && pointer
          && !m_group->model().ports.overview->active()
          && m_group->model().screens.at(pointer->x, pointer->y) == output) {
        dwindle->insertViewToward(view, layoutAttachIndex(view), pointer->x, pointer->y);
      } else {
        dwindle->insertView(view, layoutAttachIndex(view));
      }
    } else {
      m_layout->insertView(view, layoutAttachIndex(view));
    }
    // An opening window's rules can set how the column it opens in shows its windows.
    if (TabbedContainers* containers = m_layout->tabbedContainers();
        containers != nullptr && origin == LayoutAttachOrigin::OpeningView && view->m_columnClaim.display) {
      containers->setTabbed(view, *view->m_columnClaim.display == ColumnDisplay::Tabbed);
    }

    if (scrolling != nullptr && !placement) {
      const int column = scrolling->columnOf(view);
      if (initialExtentPx) {
        scrolling->setWidthFromPixels(column, scrollViewportExtent(), *initialExtentPx);
      } else if (initialExtent) {
        scrolling->setWidthFraction(column, *initialExtent);
      } else if (m_layoutConfig.scrolling.defaultExtentFraction) {
        scrolling->setWidthFraction(column, *m_layoutConfig.scrolling.defaultExtentFraction);
      } else {
        const wlr_box& geometry = view->committedContentBox();
        const int primary = scrollingVertical() ? geometry.height : geometry.width;
        if (primary > 0) {
          // A client-chosen first width is one tile and never creates a wide column; wider extents come from
          // rules, window-set-*, and resize.
          scrolling->setWidthFromPixels(column, scrollViewportExtent(), std::min(primary, scrollViewportExtent()));
        }
      }
    }
    markArrange(true);
  }

  std::unique_ptr<Layout> Workspace::previewLayout() const {
    LayoutCapture capture = m_layout->captureState();
    std::unique_ptr<Layout> preview = createLayout(m_layout->mode());
    preview->setConfig(&m_layoutConfig);
    preview->setConstraints(&viewLayoutConstraints);
    if (m_group != nullptr && m_group->output() != nullptr) {
      preview->setKeyboard(m_group->output()->keyboardRoom());
    }
    if (capture.snapshot == nullptr || !preview->restoreState(*capture.snapshot, capture.members)) {
      kLog.error("failed to restore layout preview");
      return nullptr;
    }
    return preview;
  }

  Layout::InitialSize Workspace::initialMaximizedSize(View* view, const wlr_box& usable) const {
    std::unique_ptr<Layout> preview = previewLayout();
    if (preview == nullptr) {
      return m_layout->initialSize(usable, true, std::nullopt, std::nullopt, m_focusedView);
    }
    preview->insertView(view, layoutAttachIndex(view));
    const int column = preview->columnOf(view);
    if (auto* ops = preview->columnOps(); ops != nullptr && column >= 0 && !ops->isFullWidth(column)) {
      ops->toggleFullWidth(column);
    }
    preview->arrange(usable);
    const wlr_box target = preview->targetBox(view);
    return {.width = target.width, .height = target.height};
  }

  std::optional<Layout::InitialSize> Workspace::initialNamedScrollingColumnSize(
      View* view, const wlr_box& usable, std::string_view group, std::optional<int> order, bool maximized
  ) const {
    const ScrollingLayout* scrolling = scrollingLayout();
    if (view == nullptr || scrolling == nullptr) {
      return std::nullopt;
    }
    const std::optional<NamedScrollingColumnPlacement> placement =
        namedScrollingColumnPlacement(*scrolling, view, group, order);
    if (!placement) {
      return std::nullopt;
    }

    std::unique_ptr<Layout> basePreview = previewLayout();
    auto* preview = dynamic_cast<ScrollingLayout*>(basePreview.get());
    if (preview == nullptr) {
      return std::nullopt;
    }
    if (placement->column >= preview->columns().size()) {
      return std::nullopt;
    }
    const int column = static_cast<int>(placement->column);
    joinNamedScrollingColumn(*preview, view, *placement);
    if (maximized && !preview->isFullWidth(column)) {
      preview->toggleFullWidth(column);
    }
    preview->arrange(usable);
    const wlr_box target = preview->targetBox(view);
    return Layout::InitialSize{.width = target.width, .height = target.height};
  }

  void Workspace::applyNamedScrollingColumnRule(
      View* view, std::optional<double> initialExtent, std::optional<int> initialExtentPx,
      NamedScrollingColumnChange change
  ) {
    ScrollingLayout* scrolling = scrollingLayout();
    if (view == nullptr
        || !view->mapped()
        || !view->tiled()
        || scrolling == nullptr
        || !view->namedScrollingColumnName()) {
      return;
    }
    const std::string& name = *view->namedScrollingColumnName();
    const auto restoreMaximizedColumn = [&] {
      const int column = scrolling->columnOf(view);
      if (column >= 0 && view->scheduledMaximized() && !view->maximizedToEdges() && !scrolling->isFullWidth(column)) {
        scrolling->toggleFullWidth(column);
      }
    };
    std::optional<NamedScrollingColumnPlacement> placement =
        namedScrollingColumnPlacement(*scrolling, view, name, view->namedScrollingColumnOrder());
    switch (change) {
    case NamedScrollingColumnChange::Name:
      view->m_columnClaim.ownsExtent = !placement;
      break;
    case NamedScrollingColumnChange::Order:
      if (placement && static_cast<int>(placement->column) != scrolling->columnOf(view)) {
        return;
      }
      break;
    }
    if (!placement) {
      if (change == NamedScrollingColumnChange::Order) {
        return;
      }
      const int previousColumn = scrolling->columnOf(view);
      if (previousColumn < 0 || scrolling->columns()[static_cast<size_t>(previousColumn)].views.size() == 1) {
        return;
      }

      // A late identity change can move a member from an established group to
      // a new one. Start that group in its own adjacent column.
      detachFromLayout(view);
      scrolling->insertView(view, previousColumn + 1);
      if (initialExtentPx) {
        scrolling->setWidthFromPixels(scrolling->columnOf(view), scrollViewportExtent(), *initialExtentPx);
      } else if (initialExtent) {
        scrolling->setWidthFraction(scrolling->columnOf(view), *initialExtent);
      }
      restoreMaximizedColumn();
      clampScrollToRange();
      ensureFocusedVisible();
      markArrange(true);
      return;
    }

    const int previousColumn = scrolling->columnOf(view);
    detachFromLayout(view);
    placement = namedScrollingColumnPlacement(*scrolling, view, name, view->namedScrollingColumnOrder());
    if (!placement) {
      // The earlier lookup found another member. Preserve a valid layout if a
      // future detach path ever removes more than the joining view.
      scrolling->insertView(view, std::clamp(previousColumn, 0, static_cast<int>(scrolling->columns().size())));
      kLog.error("named scrolling column '{}' disappeared while moving a view", Private{name});
    } else {
      joinNamedScrollingColumn(*scrolling, view, *placement);
    }
    restoreMaximizedColumn();
    clampScrollToRange();
    ensureFocusedVisible();
    markArrange(true);
  }

  void Workspace::layoutShow(View* view, const TileSlot* slot) {
    if (view == nullptr || !view->mapped() || !view->tiled() || view->minimized() || m_layout->columnOf(view) >= 0) {
      return;
    }
    if (slot != nullptr && m_layout->insertAtSlot(view, *slot)) {
      markArrange(true);
      return;
    }
    layoutAttach(view);
  }

  void Workspace::layoutDetach(View* view, bool animate) {
    detachFromLayout(view);
    // Removing the column can leave the offset past the end of the strip; clamp it now. Not done in arrange(), since a
    // touchpad swipe overscrolls on purpose and arranges every frame.
    clampScrollToRange();
    markArrange(animate);
  }

  int Workspace::scrollViewportExtent() const {
    const wlr_box usable = tiledArea();
    const int extent = scrollingVertical() ? usable.height : usable.width;
    return std::max(1, extent - 2 * m_layoutConfig.edgePad);
  }

  wlr_box Workspace::usableArea() const {
    if (m_group == nullptr || m_group->output() == nullptr) {
      return {};
    }
    Output* output = m_group->output();
    wlr_box area = output->tilingArea();
    if (area.width <= 0 || area.height <= 0) {
      area = output->layoutBox();
    }
    return area;
  }

  wlr_box Workspace::tiledArea() const { return applyLayoutStruts(usableArea(), m_layoutConfig.struts); }

  wlr_box Workspace::presentedTiledBox(const View* view, const Layout* layout) const {
    return tiledTargetBox(view, usableArea(), layout);
  }

  void Workspace::detachFromLayout(View* view) {
    // Release the column-wide effect while the window still owns its column.
    view->releaseColumnWideAloneEffect();
    ScrollingLayout* scrolling = scrollingLayout();
    // Measured before the removal, because it depends on where the column is.
    const double shift = scrolling != nullptr
        ? scrolling->scrollShiftForColumnRemoval(scrolling->columnOf(view), scrollViewportExtent())
        : 0.0;
    m_layout->removeView(view);
    // Outside the layout a window is never a tab; whatever presents it next finds it showing.
    m_tabs.released(view);
    releaseLayoutMotion(view);
    std::erase_if(m_motion.openers, [view](const LayoutMotion::Opener& opener) { return opener.view == view; });
    std::erase(m_motion.frozen, view);
    view->endLayoutMotion();
    if (scrolling != nullptr && shift != 0.0) {
      scrolling->setScroll(scrolling->scroll() - shift);
    }
    if (scrolling != nullptr) {
      // The column that just left may have been the focused one. Its survivor is judged now, against the column that
      // took its place, which is the first moment that pair can be measured.
      scrolling->reevaluateAfterRemoval(scrolling->columnOf(m_focusedView), scrollViewportExtent());
    }
  }

  void Workspace::clampScrollToRange() {
    if (ScrollingLayout* scrolling = scrollingLayout()) {
      scrolling->clampScroll(scrollViewportExtent());
    }
  }

  void Workspace::holdCloseSnapshot(CloseSnapshotId snapshot) {
    if (snapshot == kInvalidCloseSnapshot || m_group == nullptr) {
      return;
    }
    const auto& animation = config().animation;
    if (animation.holdsClosedTile()) {
      m_heldCloseSnapshots.push_back(snapshot);
    } else if (animation.enabled && animation.windowsMove.enabled) {
      // It fades as its neighbours slide into its space, which may wait for them to redraw.
      m_group->model().windows.closeSnapshots().hold(snapshot);
      m_heldCloseSnapshots.push_back(snapshot);
    }
  }

  void Workspace::releaseHeldCloseSnapshots() {
    if (m_heldCloseSnapshots.empty() || m_group == nullptr) {
      return;
    }
    for (const CloseSnapshotId id : std::exchange(m_heldCloseSnapshots, {})) {
      m_group->model().windows.closeSnapshots().release(id);
    }
  }

  void Workspace::markArrange(bool animate) {
    // Last mark wins, so a swipe's animated snap on release is not overridden by an unanimated motion mark in the same
    // frame.
    m_arrangeAnimate = animate;
    m_arrangePending = true;
    if (m_group != nullptr && m_group->output() != nullptr) {
      m_group->output()->markDirty(Dirty::Layout);
    }
  }

  // Tells every window whether it is alone, and whether it is the workspace's only window, but only when one of those
  // answers changed. Alone follows the membership of the alone column; the other question compares its count and
  // holder. The config version is part of both answers, so a reload is noticed even when no window moved and a window
  // replaced by another at the same time is still seen as new. The guard stops the window handlers from triggering
  // another pass.
  void Workspace::refreshAloneRuleStates() {
    if (m_refreshingAloneRules) {
      return;
    }
    const Column* only = aloneColumn(*m_layout);
    const bool aloneChanged =
        only != nullptr ? !std::ranges::equal(m_lastAloneViews, only->views) : !m_lastAloneViews.empty();
    View* soleVisible = nullptr;
    size_t visibleViewCount = 0;
    for (View* other : m_views) {
      if (!sharesWorkspace(other)) {
        continue;
      }
      ++visibleViewCount;
      if (visibleViewCount == 1) {
        soleVisible = other;
      }
    }
    if (visibleViewCount != 1) {
      soleVisible = nullptr;
    }
    const uint64_t generation = configStore().generation();
    if (!aloneChanged
        && visibleViewCount == m_lastOnlyWindowCount
        && soleVisible == m_lastOnlyWindowView
        && generation == m_lastAloneGeneration) {
      return;
    }
    if (only != nullptr) {
      m_lastAloneViews = only->views;
    } else {
      m_lastAloneViews.clear();
    }
    m_lastOnlyWindowCount = visibleViewCount;
    m_lastOnlyWindowView = soleVisible;
    m_lastAloneGeneration = generation;
    m_refreshingAloneRules = true;
    for (View* view : m_views) {
      if (view != nullptr && view->mapped()) {
        view->notifyAloneStateChanged();
      }
    }
    m_refreshingAloneRules = false;
  }

  void Workspace::flushArrange() {
    if (m_arrangePending) {
      arrange(m_arrangeAnimate);
    }
  }

  std::unique_ptr<Layout> Workspace::previewArrangedLayout() const {
    auto preview = previewLayout();
    if (preview != nullptr) {
      preview->arrange(tiledArea());
    }
    return preview;
  }

  namespace {
    // The size a tile's client draws at in `box`: the box clamped to the client's size hints.
    View::ClientSize tiledClientSize(const View* view, const wlr_box& box) {
      if (view->maximizedToEdges()) {
        return {.width = box.width, .height = box.height};
      }
      const SizeHints hints = view->sizeHints();
      return {.width = clampWidth(box.width, hints), .height = clampHeight(box.height, hints)};
    }
  } // namespace

  void Workspace::requestSlotSize(View* view) {
    if (!view->mapped() || !view->tiled() || view->scheduledFullscreen() || m_layout->columnOf(view) < 0) {
      return;
    }
    const View::ClientSize size = tiledClientSize(view, tiledTargetBox(view, m_group->output()->tilingArea()));
    if (const View::ClientSize scheduled = view->scheduledSize();
        size.width > 0 && size.height > 0 && (scheduled.width != size.width || scheduled.height != size.height)) {
      view->requestTiledSize(size.width, size.height);
    }
  }

  void Workspace::arrange(bool animate) {
    using ArrangeClock = std::chrono::steady_clock;
    const auto arrangeStart = ArrangeClock::now();
    auto arrangeMark = arrangeStart;
    std::string arrangePhases;
    const auto arrangePhase = [&](const char* name) {
      const auto now = ArrangeClock::now();
      arrangePhases +=
          std::format(" {} {:.1f}", name, std::chrono::duration<double, std::milli>(now - arrangeMark).count());
      arrangeMark = now;
    };
    const auto arrangeReport = [&] {
      if (std::chrono::duration<double, std::milli>(ArrangeClock::now() - arrangeStart).count() > 2.0) {
        kLog.debug("workspace {} arrange phases (ms):{}", m_index, arrangePhases);
      }
    };
    // Clearing here, rather than only in flushArrange, is what makes mixing the two safe: a direct arrange() satisfies
    // whatever was marked earlier in the frame, so the flush does not repeat it.
    m_arrangePending = false;
    // Held close snapshots outlive this arrange only while its tiles wait for their clients.
    struct HeldRelease {
      Workspace& workspace;
      explicit HeldRelease(Workspace& owner) : workspace(owner) {}
      HeldRelease(const HeldRelease&) = delete;
      HeldRelease& operator=(const HeldRelease&) = delete;
      ~HeldRelease() {
        if (workspace.m_motion.wait == LayoutMotion::Wait::None) {
          workspace.releaseHeldCloseSnapshots();
        }
      }
    } heldRelease{*this};
    refreshAloneRuleStates();
    // Column membership and floating fullscreen windows determine whether the focused tile is lifted.
    if (m_focusedView != nullptr) {
      m_focusedView->syncTransientSceneParent();
    }
    // Layout math and client configures must run even for hidden workspaces: clients (games especially) change
    // fullscreen state while another workspace is active, and skipping the configure here leaves them with a stale size
    // (fullscreen at tile size, windowed at output size, ...).
    if (m_group == nullptr || m_group->output() == nullptr) {
      return;
    }
    Output* output = m_group->output();
    wlr_box usable = output->tilingArea();
    if (usable.width <= 0 || usable.height <= 0) {
      wlr_output_layout_get_box(m_group->model().screens.layout(), output->wlr(), &usable);
    }
    if (usable.width <= 0 || usable.height <= 0) {
      return;
    }

    arrangePhase("alone");
    m_layout->setKeyboard(output->keyboardRoom());
    m_layout->arrange(applyLayoutStruts(usable, m_layoutConfig.struts));
    arrangePhase("layout");
    // Tab visibility follows the layout on hidden workspaces too, so a workspace always comes back showing the right
    // tabs.
    m_tabs.sync();
    // A maximized float keeps the margin a maximized tile keeps, so it follows every change an arrange follows: gap,
    // border, struts, and the usable area.
    for (View* view : m_views) {
      if (view != nullptr && !view->tiled()) {
        view->refitFloatingMaximized(animate);
        view->refitFloatingSnapped(animate);
      }
    }
    // The map-time IPC event can fire before this arrange runs, leaving the previous window positions in the listing.
    // Re-emit now that the layout boxes are settled; the event pacer merges it with the other changes of this interval.
    arrangePhase("tabs+refit");
    m_group->model().ports.events->windowsChanged();
    struct ResizeRequest {
      View* view;
      int width;
      int height;
    };
    // Plan size requests before presenting the new layout. A close barrier may need to retain both the old box and the
    // old client buffer until windows_out finishes. A client whose committed geometry never matches a stable configure
    // (Chromium CSD) must not replay its resize on every focus arrange.
    std::vector<ResizeRequest> resizeRequests;
    for (View* view : m_views) {
      if (view == nullptr || !view->mapped() || !view->tiled()) {
        continue;
      }
      if (m_layout->columnOf(view) < 0) {
        continue;
      }
      if (view->scheduledFullscreen()) {
        wlr_box fullArea{};
        wlr_output_layout_get_box(m_group->model().screens.layout(), output->wlr(), &fullArea);
        if (fullArea.width > 0
            && fullArea.height > 0
            && (view->scheduledSize().width != fullArea.width || view->scheduledSize().height != fullArea.height)) {
          view->configureSize(fullArea.width, fullArea.height);
        }
        if (animate) {
          view->beginResizeAnimation(fullArea.width, fullArea.height, true);
        }
        continue;
      }
      const View::ClientSize size = tiledClientSize(view, tiledTargetBox(view, usable));
      const View::ClientSize scheduled = view->scheduledSize();
      if (scheduled.width != size.width || scheduled.height != size.height) {
        resizeRequests.push_back({.view = view, .width = size.width, .height = size.height});
      }
    }
    // Visual state below (scroll, positions) only applies while visible.
    OverviewPort& overview = *m_group->model().ports.overview;
    const bool overviewActive = overview.active();
    arrangePhase("plan");
    if (!m_active && !m_inSwitchTransition && !overviewActive) {
      for (const ResizeRequest& request : resizeRequests) {
        request.view->requestTiledSize(request.width, request.height);
      }
      arrangePhase("requests");
      arrangeReport();
      return;
    }

    // One positioning path for every layout: targets already include any
    // layout-specific offset, and each view animates or snaps itself.
    applyPositions(animate);
    arrangePhase("positions");
    // Clients get their final size as the motion starts, so they lay out once and early. Under the pointer a client is
    // sent one size at a time: its next commit asks for the box of that moment (requestSlotSize).
    const bool pointerResize = m_group->model().ports.pointer->isResizingWorkspace(this);
    for (const ResizeRequest& request : resizeRequests) {
      if (!pointerResize || !request.view->tiledSizeRequestInFlight()) {
        request.view->requestTiledSize(request.width, request.height);
      }
      syncViewPresentation(request.view);
    }
    arrangePhase("requests");
    if (overviewActive) {
      overview.onWorkspaceArranged(this);
    }
    arrangePhase("overview");
    arrangeReport();
  }

  void Workspace::syncViewPresentation(View* view) {
    if (view == nullptr || !view->mapped() || m_group == nullptr || m_group->output() == nullptr) {
      return;
    }
    // A window under an interactive move spans outputs unclipped; leave it as presentGrabbedViewSpanning set it
    // (re-deriving presentation mid-drag flickers A<->B).
    if (m_group->model().ports.pointer->isDraggingView(view)) {
      return;
    }
    Output* output = m_group->output();
    wlr_box outputBox{};
    wlr_output_layout_get_box(m_group->model().screens.layout(), output->wlr(), &outputBox);
    wlr_box usable = output->tilingArea();
    if (usable.width <= 0 || usable.height <= 0) {
      usable = outputBox;
    }

    // Position from the node's CURRENT position, not the layout target: during position animations (column swaps, drag
    // drops) the node lags the target, and presentation derived from the target lands displaced on screen (cut-off
    // borders that reappear as the window settles).
    const int nodeX = view->layoutX();
    const int nodeY = view->layoutY() - view->lift();

    // Each case only decides the region the view occupies; everything after is common. Keeping that region off the
    // neighbouring output is the job of the output's clipped scene roots, not of this function.
    wlr_box target{};
    const bool overviewActive = m_group->model().ports.overview->active();
    const bool normallyVisible = view->pinned() || m_active || m_inSwitchTransition;

    if (view->pinned()) {
      // Pinned views have no workspace slide, but retain pending resize targets.
      const auto [width, height] = view->floatingSize();
      target = {nodeX, nodeY, width, height};
    } else {
      if (!normallyVisible && !overviewActive) {
        return;
      }

      if (view->layoutFullscreen()) {
        if (m_layout->columnOf(view) < 0) {
          view->applyFullscreenLayout();
          view->setNodeEnabled(normallyVisible);
          return;
        }
        // Fullscreen covers the output and draws no decorations.
        target = {nodeX + m_slideOffsetX, nodeY + m_slideOffsetY, outputBox.width, outputBox.height};
      } else {
        // Floating views keep a pending requested size after a drag ends, until the client redraws. Tiled views
        // follow the box the layout assigned them.
        const bool inLayout = m_layout->columnOf(view) >= 0;
        const auto [floatingWidth, floatingHeight] = view->floatingSize();
        const wlr_box sized = inLayout ? tiledTargetBox(view, usable)
                                       : wlr_box{.x = 0, .y = 0, .width = floatingWidth, .height = floatingHeight};
        // A view that just joined the layout has no slot until the pending arrange. Presenting the empty slot would
        // erase the box it still shows, and that arrange would then place it like an opener instead of moving it.
        if (inLayout && (sized.width <= 0 || sized.height <= 0)) {
          view->setNodeEnabled(normallyVisible);
          return;
        }
        target = {nodeX + m_slideOffsetX, nodeY + m_slideOffsetY, sized.width, sized.height};
      }
    }

    view->setNodeEnabled(normallyVisible);
    view->applyPresentation(target);
  }

  void Workspace::applyPositions(bool animate) {
    const bool overviewActive = m_group != nullptr && m_group->model().ports.overview->active();
    if ((!m_active && !m_inSwitchTransition && !overviewActive) || m_group == nullptr || m_group->output() == nullptr) {
      return;
    }
    Output* output = m_group->output();
    wlr_box outputBox{};
    wlr_output_layout_get_box(m_group->model().screens.layout(), output->wlr(), &outputBox);
    wlr_box usable = output->tilingArea();
    if (usable.width <= 0 || usable.height <= 0) {
      usable = outputBox;
    }
    // Floating windows are clamped to the grabbable margin only when the area
    // that bounds them changed: an arrange driven by anything else (a focus
    // reveal putting the strip on show, a window opening) must never
    // reposition them.
    wlr_box floats = output->floatingArea();
    if (floats.width <= 0 || floats.height <= 0) {
      floats = outputBox;
    }
    const bool floatsChanged = floats.x != m_lastFloatingArea.x
        || floats.y != m_lastFloatingArea.y
        || floats.width != m_lastFloatingArea.width
        || floats.height != m_lastFloatingArea.height;
    const wlr_box previousFloats = m_lastFloatingArea;
    m_lastFloatingArea = floats;
    // A float that sat fully inside the old area stays fully inside the new one, so a bar that reserves its space
    // after the window mapped (a session start) never hides the window's edge; other floats only stay grabbable.
    const auto keepInside = [&](View* view) {
      const wlr_box& geo = view->committedContentBox();
      const int x = view->layoutTargetX();
      const int y = view->layoutTargetY();
      // The server title bar sits above the content box.
      const int titleBar = std::max(0, view->titleBarHeight());
      const auto inside = [&](const wlr_box& area) {
        return x >= area.x && y - titleBar >= area.y && x + geo.width <= area.x + area.width
            && y + geo.height <= area.y + area.height;
      };
      if (previousFloats.width <= 0 || !inside(previousFloats) || inside(floats) || geo.width > floats.width
          || geo.height + titleBar > floats.height) {
        return false;
      }
      const int nx = std::clamp(x, floats.x, floats.x + floats.width - geo.width);
      const int ny = std::clamp(y, floats.y + titleBar, floats.y + floats.height - geo.height);
      if (animate) {
        view->animateTo(nx, ny);
      } else {
        view->setPosition(nx, ny);
      }
      return true;
    };

    // Fullscreen and floating views position themselves. Established tiled members share windows_move below, while an
    // opening tiled lifecycle view is presented directly at its final slot.
    for (View* view : m_views) {
      if (view == nullptr || !view->mapped()) {
        continue;
      }
      if (view->layoutFullscreen()) {
        // Fullscreen openers bypass tiled admission, including a request received before the first tiled arrange.
        view->resumeTiledOpening();
        const wlr_box target = fullscreenTargetBox(view);
        if (view->fullscreenOpeningActive()) {
          // windows_in carries the node while the opener scales inside this box; the layout keeps only the target.
          view->setLayoutTarget(target.x, target.y);
          view->presentBox(target);
          continue;
        }
        if (animate) {
          view->animateTo(target.x, target.y);
        } else {
          view->setPosition(target.x, target.y);
        }
        syncViewPresentation(view);
        continue;
      }

      if (m_layout->columnOf(view) < 0) {
        // Floating (non-fullscreen): clip + enable against the home output. A maximized or snapped one was refit above.
        if (floatsChanged && !view->fillsPlace() && !keepInside(view)) {
          view->clampFloatingPosition();
        }
        syncViewPresentation(view);
      }
    }
    placeTiles(usable, animate);
  }

  namespace {

    bool sameBox(const wlr_box& a, const wlr_box& b) {
      return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    }

    float motionDirection(const wlr_box& from, const wlr_box& to) {
      for (const int delta : {to.x - from.x, to.y - from.y, to.width - from.width}) {
        if (delta != 0) {
          return delta < 0 ? -1.0F : 1.0F;
        }
      }
      return 1.0F;
    }

    // Squared distance a member's centre travels, in quarter pixels so no rounding is needed.
    long travelSquared(const wlr_box& from, const wlr_box& to) {
      const long dx = (2L * to.x + to.width) - (2L * from.x + from.width);
      const long dy = (2L * to.y + to.height) - (2L * from.y + from.height);
      return dx * dx + dy * dy;
    }

    // The progress speed, per second, at which a restarted motion keeps its members moving as fast as they were: the
    // least-squares fit of every member's current edge velocity onto its new span. Only members present in both
    // motions count; 0 when nothing carries over.
    template <typename Entries>
    double carriedProgressSpeed(const Entries& previous, const Entries& next, double previousSpeed, bool size) {
      if (previousSpeed == 0.0 || !std::isfinite(previousSpeed)) {
        return 0.0;
      }
      double along = 0.0;
      double squared = 0.0;
      for (const auto& entry : next) {
        const auto old =
            std::ranges::find_if(previous, [&entry](const auto& candidate) { return candidate.view == entry.view; });
        if (old == previous.end()) {
          continue;
        }
        const std::array<double, 2> oldSpan = size
            ? std::array<double, 2>{static_cast<double>(old->to.width - old->from.width),
                                    static_cast<double>(old->to.height - old->from.height)}
            : std::array<double, 2>{static_cast<double>(old->to.x - old->from.x),
                                    static_cast<double>(old->to.y - old->from.y)};
        const std::array<double, 2> newSpan = size
            ? std::array<double, 2>{static_cast<double>(entry.to.width - entry.from.width),
                                    static_cast<double>(entry.to.height - entry.from.height)}
            : std::array<double, 2>{static_cast<double>(entry.to.x - entry.from.x),
                                    static_cast<double>(entry.to.y - entry.from.y)};
        for (size_t axis = 0; axis < 2; ++axis) {
          along += oldSpan[axis] * previousSpeed * newSpan[axis];
          squared += newSpan[axis] * newSpan[axis];
        }
      }
      return squared > 0.0 ? along / squared : 0.0;
    }

    // Starts a 0 -> 1 motion timeline, from the carried speed when its curve is a spring that can use one.
    void startTimeline(AnimatedValue& value, bool& physics, int durationMs, const AnimationCurve& curve, double speed) {
      value.snap(0.0);
      physics = curve.easing == Easing::Spring && speed > 0.0;
      if (physics) {
        value.settleSpring(1.0, curve.spring, speed);
      } else {
        value.retarget(1.0, durationMs, curve);
      }
    }

  } // namespace

  void Workspace::applyTiledMotion(const wlr_box& usable, bool animate) {
    const SceneUpdateBatch batch(m_group->model().layers.scene());
    const bool overviewActive = m_group->model().ports.overview->active();

    struct Member {
      View* view;
      wlr_box from;
      wlr_box to;
      bool opening;
    };
    std::vector<Member> members;
    for (View* view : m_views) {
      if (view == nullptr
          || !view->mapped()
          || !view->tiled()
          || view->layoutFullscreen()
          || m_layout->columnOf(view) < 0) {
        continue;
      }
      const wlr_box slot = tiledTargetBox(view, usable);
      // Read before setLayoutTarget: an opener has no placement yet, whatever box its map commit presented at the
      // node's default origin.
      const wlr_box& presented = view->presentedBox();
      const bool positioned = view->positioned() && presented.width > 0 && presented.height > 0;
      const bool opening = !positioned || view->tiledOpeningDeferred();
      const std::optional<wlr_box> openingLayoutBox = view->openingLayoutBox();
      view->setLayoutTarget(slot.x, slot.y);
      if ((!view->onActiveWorkspace() && !m_inSwitchTransition && !overviewActive)
          || slot.width <= 0
          || slot.height <= 0) {
        releaseLayoutMotion(view);
        view->endLayoutMotion();
        view->presentTiledBox(slot);
        continue;
      }
      const wlr_box from = openingLayoutBox.value_or(
          wlr_box{.x = view->layoutX(), .y = view->layoutY(), .width = presented.width, .height = presented.height}
      );
      const wlr_box to = slot;
      members.push_back({
          .view = view,
          .from = positioned ? from : wlr_box{},
          .to = to,
          .opening = opening,
      });
    }

    const auto& animation = config().animation;
    const auto& move = animation.windowsMove;
    // An interactive resize steps with the pointer: it may hold a step for its clients, but never slides into one.
    const bool pointerResize = m_group->model().ports.pointer->isResizingWorkspace(this);
    const bool animateMove = animate && !pointerResize && animation.enabled && move.enabled && move.durationMs > 0;
    std::vector<LayoutMotion::ViewEntry> views;
    std::vector<Member> stableViews;
    for (const Member& member : members) {
      if (member.opening) {
        continue;
      }
      if (sameBox(member.from, member.to)) {
        stableViews.push_back(member);
        continue;
      }
      // An opener still sliding in keeps its content on the edge it slides in by; any other member keeps it on the
      // edges that stay put, so a tile resized from its left or top edge shows the part its client keeps in place.
      const auto running = std::ranges::find_if(m_motion.views, [&](const LayoutMotion::ViewEntry& entry) {
        return entry.view == member.view;
      });
      const MotionAnchor still{
          .right = member.from.x != member.to.x
              && member.from.x + member.from.width == member.to.x + member.to.width,
          .bottom = member.from.y != member.to.y
              && member.from.y + member.from.height == member.to.y + member.to.height,
      };
      const bool slidingIn = running != m_motion.views.end() && running->slidingIn;
      views.push_back({
          .view = member.view,
          .from = member.from,
          .to = member.to,
          .direction = motionDirection(member.from, member.to),
          .anchor = slidingIn ? running->anchor : still,
          .slidingIn = slidingIn,
      });
    }

    // windows_resize.wait_for_redraw turns a reflow that resizes established members into one switch: their frames are
    // frozen and openers stay hidden until every resized client has redrawn, then all land in the same frame.
    const bool wait = animate
        && animation.windowsResize.waitsForClient(animation.enabled)
        && std::ranges::any_of(views, [](const LayoutMotion::ViewEntry& entry) {
             return entry.from.width != entry.to.width || entry.from.height != entry.to.height;
           });

    // A fresh map that takes space from established members slides in with them: it joins the geometry motion from a
    // zero-thickness box on the far side of its slot, so its moving edge travels with the yielding neighbour's on the
    // same timelines. One that takes nobody's space starts windows_in in its final slot on the same tick. View::handleMap
    // only hides it until this arrange places it. A member that merely rejoins the layout, from floating or from
    // another workspace, keeps whatever it is already showing.
    std::vector<MotionBox> yielding;
    yielding.reserve(views.size() + stableViews.size());
    for (const LayoutMotion::ViewEntry& entry : views) {
      yielding.push_back({.from = entry.from, .to = entry.to});
    }
    // The members standing still tell a tile inserted between others from a strip that scrolls as a whole.
    for (const Member& member : stableViews) {
      yielding.push_back({.from = member.from, .to = member.to});
    }
    const bool customOpen = effectRegistry().animationEffect(AnimationEvent::WindowsIn) != nullptr;
    std::vector<View*> openingViews;
    for (const Member& member : members) {
      if (!member.opening) {
        continue;
      }
      if (wait && member.view->tiledOpeningDeferred()) {
        std::erase_if(m_motion.openers, [&](const LayoutMotion::Opener& held) { return held.view == member.view; });
        m_motion.openers.push_back({.view = member.view, .box = member.to});
        continue;
      }
      if (const std::optional<SlideIn> slide =
              animateMove && !wait && !customOpen ? slideInFrom(member.to, yielding, usable) : std::nullopt) {
        member.view->slideTiledOpening();
        views.push_back({
            .view = member.view,
            .from = slide->from,
            .to = member.to,
            .direction = motionDirection(slide->from, member.to),
            .anchor = slide->anchor,
            .slidingIn = true,
        });
        continue;
      }
      member.view->resumeTiledOpening();
      member.view->endLayoutMotion();
      member.view->presentTiledBox(member.to);
      // Lifecycle actors are overlays while established peers reflow underneath. Reassert that ordering on every
      // arrange because an older peer may have been raised for an interrupted rearrangement.
      member.view->raiseToTop();
      openingViews.push_back(member.view);
    }
    for (const Member& member : stableViews) {
      // A client may still owe the buffer for a completed resize. Remove the view from any old motion, then retain the
      // compositor-owned endpoint until that exact configure and size have committed.
      releaseLayoutMotion(member.view);
      member.view->completeLayoutMotion(member.to);
      syncViewPresentation(member.view);
    }

    // A running or held motion heading for the same layout keeps going; anything else restarts from the current boxes.
    if ((m_motion.progress.animating() || m_motion.size.animating() || m_motion.wait != LayoutMotion::Wait::None)
        && !views.empty()
        && views.size() == m_motion.views.size()) {
      bool same = true;
      for (size_t i = 0; i < views.size() && same; ++i) {
        same = views[i].view == m_motion.views[i].view && sameBox(views[i].to, m_motion.views[i].to);
      }
      if (same) {
        return;
      }
    }
    for (const LayoutMotion::ViewEntry& running : m_motion.views) {
      if (std::ranges::none_of(views, [&](const LayoutMotion::ViewEntry& entry) {
            return entry.view == running.view;
          })) {
        running.view->endLayoutMotion();
      }
    }

    // A pair of positioned members whose side relation changes cannot stay disjoint; the focused one passes over the
    // other, since it is the window the user acted on, and otherwise the one travelling farther.
    std::vector<bool> raise(views.size(), false);
    for (size_t i = 0; i < views.size(); ++i) {
      for (size_t j = i + 1; j < views.size(); ++j) {
        const MotionBox a{views[i].from, views[i].to};
        const MotionBox b{views[j].from, views[j].to};
        if (keepsSeparation(a, b)) {
          continue;
        }
        if (views[i].view == m_focusedView || views[j].view == m_focusedView) {
          raise[views[i].view == m_focusedView ? i : j] = true;
        } else {
          raise[travelSquared(a.from, a.to) > travelSquared(b.from, b.to) ? i : j] = true;
        }
      }
    }

    if (views.empty()) {
      endLayoutMotion();
      return;
    }
    if (!wait) {
      // Openers held by an earlier wait were resumed with the others above.
      m_motion.openers.clear();
    }
    if (!animateMove && !wait) {
      endLayoutMotion();
      for (const Member& member : members) {
        member.view->presentTiledBox(member.to);
      }
      return;
    }

    // A slide that grows a member starts once its client has redrawn, unless it bends a running slide.
    const bool underway = m_motion.progress.animating() || m_motion.size.animating();
    // The overview's cards stay live, so nothing covers a wait there.
    const bool slideWaits =
        !wait && !underway && !overviewActive && std::ranges::any_of(views, &LayoutMotion::ViewEntry::grows);
    if (slideWaits && m_motion.wait == LayoutMotion::Wait::Timing && m_motion.then == LayoutMotion::Then::Slide) {
      // The clients' time limit runs from the first of these layout changes.
      m_motion.views = std::move(views);
    } else if (wait || slideWaits) {
      m_motion.views = std::move(views);
      m_motion.progress.snap(0.0);
      m_motion.size.snap(0.0);
      m_motion.progressPhysics = false;
      m_motion.sizePhysics = false;
      m_motion.wait = LayoutMotion::Wait::Armed;
      m_motion.then = wait ? LayoutMotion::Then::Switch : LayoutMotion::Then::Slide;
    } else {
      // An interrupted motion hands its speed to the next one, so repeated actions bend the motion instead of stopping
      // it and starting again from rest.
      const double positionSpeed = m_motion.progress.animating()
          ? carriedProgressSpeed(m_motion.views, views, m_motion.progress.velocity(), false)
          : 0.0;
      const double sizeSpeed =
          m_motion.size.animating() ? carriedProgressSpeed(m_motion.views, views, m_motion.size.velocity(), true) : 0.0;
      m_motion.views = std::move(views);
      m_motion.wait = LayoutMotion::Wait::None;
      startLayoutTimelines(positionSpeed, sizeSpeed);
    }

    const Output& output = *m_group->output();
    for (size_t i = 0; i < m_motion.views.size(); ++i) {
      const LayoutMotion::ViewEntry& entry = m_motion.views[i];
      entry.view->beginLayoutMotion(
          entry.direction, entry.anchor, !output.overlaps(entry.from) && output.overlaps(entry.to)
      );
      if (!wait
          && !entry.slidingIn
          && (entry.from.width != entry.to.width || entry.from.height != entry.to.height)) {
        entry.view->holdFrameForResize(entry.from, entry.to, slideWaits);
      }
      entry.view->presentTiledBox(entry.from);
      // Freeze what a resized member shows, so its client's redraw stays out of sight until the switch.
      if (wait
          && (entry.from.width != entry.to.width || entry.from.height != entry.to.height)
          && !std::ranges::contains(m_motion.frozen, entry.view)) {
        if (const CloseSnapshotId id = entry.view->captureHeldSnapshot(); id != kInvalidCloseSnapshot) {
          trackCloseSnapshot(id, entry.view->presentedBox());
          m_heldCloseSnapshots.push_back(id);
          m_motion.frozen.push_back(entry.view);
        }
      }
      if (raise[i] && entry.view != m_focusedView) {
        entry.view->raiseToTop();
      }
    }
    // Raised last, so it also passes over every other window raised above.
    for (size_t i = 0; i < m_motion.views.size(); ++i) {
      if (raise[i] && m_motion.views[i].view == m_focusedView) {
        m_motion.views[i].view->raiseToTop();
      }
    }
    for (View* view : openingViews) {
      view->raiseToTop();
    }
    m_group->output()->requestFrame();
  }

  void Workspace::startLayoutTimelines(double positionSpeed, double sizeSpeed) {
    const auto& animation = config().animation;
    const auto& move = animation.windowsMove;
    const auto& resize = animation.windowsResize;
    startTimeline(m_motion.progress, m_motion.progressPhysics, move.durationMs, move.curve, positionSpeed);
    m_motion.geometryCurve.reset(move.curve);
    // Without windows_resize the size lands at once while the position still moves.
    if (resize.enabled) {
      startTimeline(m_motion.size, m_motion.sizePhysics, resize.durationMs, resize.curve, sizeSpeed);
      m_motion.sizeCurve.reset(resize.curve);
    } else {
      m_motion.size.snap(1.0);
      m_motion.sizePhysics = false;
    }
  }

  bool Workspace::tickLayoutMotionWait(double nowMsec) {
    if (m_motion.wait == LayoutMotion::Wait::Armed) {
      m_motion.wait = LayoutMotion::Wait::Timing;
      m_motion.waitStartMsec = nowMsec;
    }
    const auto answered = [](const View* view) { return !view->tiledSizeRequestPending(); };
    bool ready = std::ranges::all_of(m_motion.views, [&](const LayoutMotion::ViewEntry& entry) {
      return answered(entry.view) || (m_motion.then == LayoutMotion::Then::Slide && !entry.grows());
    });
    for (const LayoutMotion::Opener& opener : m_motion.openers) {
      ready = ready && (!heldOpenerAlive(opener.view) || answered(opener.view));
    }
    if (!ready && nowMsec - m_motion.waitStartMsec < kRedrawWaitMs) {
      return true;
    }

    m_motion.wait = LayoutMotion::Wait::None;
    if (m_motion.then == LayoutMotion::Then::Slide) {
      releaseHeldCloseSnapshots();
      for (const LayoutMotion::ViewEntry& entry : m_motion.views) {
        entry.view->startResizeSlide();
      }
      startLayoutTimelines(0.0, 0.0);
      return false;
    }
    // One switch: the frozen frames go, the openers appear, and every member lands at its target in this tick.
    releaseHeldCloseSnapshots();
    resumeHeldOpeners();
    m_motion.progress.snap(1.0);
    m_motion.size.snap(1.0);
    if (m_group != nullptr) {
      m_group->model().ports.pointer->resumeTiledResize(this);
    }
    return false;
  }

  bool Workspace::heldOpenerAlive(const View* view) const {
    return std::ranges::contains(m_views, view) && view->mapped() && m_layout->columnOf(view) >= 0;
  }

  void Workspace::resumeHeldOpeners() {
    m_motion.frozen.clear();
    for (const LayoutMotion::Opener& opener : std::exchange(m_motion.openers, {})) {
      if (!heldOpenerAlive(opener.view)) {
        continue;
      }
      opener.view->resumeTiledOpening();
      opener.view->endLayoutMotion();
      opener.view->presentTiledBox(opener.box);
      opener.view->raiseToTop();
    }
  }

  bool Workspace::tickLayoutMotion(double nowMsec) {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    for (const LayoutMotion::ViewEntry& entry : m_motion.views) {
      entry.view->paceBehindHeldFrame(&now);
    }
    if (m_motion.wait != LayoutMotion::Wait::None && tickLayoutMotionWait(nowMsec)) {
      return true;
    }
    const bool positionTicked = m_motion.progress.tick(nowMsec);
    const bool sizeTicked = m_motion.size.tick(nowMsec);
    // One progress unit spans each member's whole travel, so the longest travel sets the pixel scale.
    int travel = 1;
    int resize = 1;
    for (const LayoutMotion::ViewEntry& entry : m_motion.views) {
      travel = std::max({travel, std::abs(entry.to.x - entry.from.x), std::abs(entry.to.y - entry.from.y)});
      resize = std::max(
          {resize, std::abs(entry.to.width - entry.from.width), std::abs(entry.to.height - entry.from.height)}
      );
    }
    // A carried-speed spring settles on its own solver; stop it once no member's pixel can change.
    if (m_motion.progressPhysics || m_motion.sizePhysics) {
      static_cast<void>(m_motion.progress.finishSpringTail(travel));
      static_cast<void>(m_motion.size.finishSpringTail(resize));
    }
    const bool running = m_motion.progress.animating() || m_motion.size.animating();
    const bool needsFinalPresentation = !running && !m_motion.views.empty();
    if (!positionTicked && !sizeTicked && !needsFinalPresentation) {
      return false;
    }

    const auto [position, size] = layoutMotionProgress();
    for (const LayoutMotion::ViewEntry& entry : m_motion.views) {
      if (entry.view->mapped() && m_layout->columnOf(entry.view) >= 0) {
        const wlr_box box = interpolateBox(entry.from, entry.to, position, size);
        entry.view->handOverHeldFrame(box, entry.to);
        entry.view->presentTiledBox(box);
      }
    }
    if (running) {
      return true;
    }

    std::vector<LayoutMotion::ViewEntry> views = std::move(m_motion.views);
    m_motion.views.clear();
    for (const LayoutMotion::ViewEntry& entry : views) {
      if (entry.view->mapped() && m_layout->columnOf(entry.view) >= 0) {
        entry.view->completeLayoutMotion(entry.to);
      } else {
        entry.view->endLayoutMotion();
      }
    }
    return false;
  }

  void Workspace::endLayoutMotion() {
    m_motion.wait = LayoutMotion::Wait::None;
    releaseHeldCloseSnapshots();
    resumeHeldOpeners();
    m_motion.progress.snap(1.0);
    m_motion.size.snap(1.0);
    std::vector<LayoutMotion::ViewEntry> views = std::move(m_motion.views);
    m_motion.views.clear();
    for (const LayoutMotion::ViewEntry& entry : views) {
      entry.view->endLayoutMotion();
    }
  }

  void Workspace::trackCloseSnapshot(CloseSnapshotId id, const wlr_box& outputBox) {
    const wlr_box canvas{outputBox.x - m_slideOffsetX, outputBox.y - m_slideOffsetY, outputBox.width, outputBox.height};
    m_trackedCloseSnapshots.push_back({.id = id, .canvas = canvas});
    syncCloseSnapshots();
  }

  void Workspace::syncCloseSnapshots() {
    if (m_group == nullptr) {
      return;
    }
    CloseSnapshots& snapshots = m_group->model().windows.closeSnapshots();
    std::erase_if(m_trackedCloseSnapshots, [&snapshots](const TrackedCloseSnapshot& snapshot) {
      return !snapshots.alive(snapshot.id);
    });

    const bool visible = m_active || m_inSwitchTransition;
    for (const TrackedCloseSnapshot& snapshot : m_trackedCloseSnapshots) {
      snapshots.present(
          snapshot.id, snapshot.canvas.x + m_slideOffsetX, snapshot.canvas.y + m_slideOffsetY, visible
      );
    }
  }

  void Workspace::discardCloseSnapshots() {
    if (m_group != nullptr) {
      CloseSnapshots& snapshots = m_group->model().windows.closeSnapshots();
      for (const TrackedCloseSnapshot& snapshot : m_trackedCloseSnapshots) {
        // Keep the snapshot alive until the normal post-tick reap. Destroying it while a WorkspaceGroup animation tick
        // runs would leave the pass a freed owner.
        snapshots.present(snapshot.id, snapshot.canvas.x, snapshot.canvas.y, false);
      }
    }
    m_trackedCloseSnapshots.clear();
  }

  void Workspace::releaseLayoutMotion(View* view) {
    std::erase_if(m_motion.views, [view](const LayoutMotion::ViewEntry& entry) { return entry.view == view; });
  }

  const AnimatedValue* Workspace::layoutMotionValue() const {
    return m_motion.progress.animating() ? &m_motion.progress : nullptr;
  }

  bool Workspace::inTabGroup(const View* view) const {
    const int column = m_layout->columnOf(view);
    return column >= 0 && tabGroupOf(m_layout->columns()[static_cast<size_t>(column)], view) != nullptr;
  }

  wlr_box Workspace::tiledTargetBox(const View* view, const wlr_box& usable, const Layout* layout) const {
    wlr_box target = (layout != nullptr ? layout : m_layout.get())->targetBox(view);
    if (view == nullptr || !view->maximizedToEdges()) {
      return contentBoxInTile(target, view != nullptr ? view->titleBarHeight() : 0);
    }
    if (scrollingLayout() != nullptr) {
      const bool vertical = scrollingVertical();
      const wlr_box tiled = applyLayoutStruts(usable, m_layoutConfig.struts);
      if (vertical) {
        target.x = usable.x;
        target.y = usable.y + target.y - tiled.y;
      } else {
        target.y = usable.y;
        target.x = usable.x + target.x - tiled.x;
      }
    } else {
      target.x = usable.x;
      target.y = usable.y;
    }
    target.width = usable.width;
    target.height = usable.height;
    const Layout& source = layout != nullptr ? *layout : *m_layout;
    return contentBoxInTile(source.keyboard().beside(target, source.keyboardSides()), view->titleBarHeight());
  }

  wlr_box Workspace::fullscreenTargetBox(const View* view, const Layout* layout) const {
    wlr_box outputBox{};
    if (m_group == nullptr || m_group->output() == nullptr) {
      return outputBox;
    }
    wlr_output_layout_get_box(m_group->model().screens.layout(), m_group->output()->wlr(), &outputBox);
    const Layout& source = layout != nullptr ? *layout : *m_layout;
    const auto* scrolling =
        source.mode() == LayoutMode::Scrolling ? static_cast<const ScrollingLayout*>(&source) : nullptr;
    const int column = source.columnOf(view);
    if (scrolling == nullptr || column < 0) {
      return outputBox;
    }
    // A fullscreen member of the strip stays anchored to its own column, so scrolling still carries it off-screen.
    const bool vertical = scrollingVertical();
    const int position = (vertical ? outputBox.y : outputBox.x)
        + scrolling->columnX(column, scrollViewportExtent())
        + m_layoutConfig.edgePad
        - static_cast<int>(std::lround(scrolling->scroll()));
    if (vertical) {
      outputBox.y = position;
    } else {
      outputBox.x = position;
    }
    return outputBox;
  }

  View* Workspace::focusAlongStrip(int direction) {
    flushArrange();
    if (const auto horizontal = m_layout->focusHorizontalLeaf(m_focusedView, direction)) {
      return *horizontal;
    }
    const int current = m_layout->columnOf(m_focusedView);
    const int target = current + direction;
    if (current < 0 || target < 0 || target >= static_cast<int>(m_layout->columns().size())) {
      return nullptr;
    }
    return columnEntry(m_layout->columns()[static_cast<size_t>(target)]);
  }

  View* Workspace::focusWithinLane(int direction) {
    flushArrange();
    if (const auto vertical = m_layout->focusVerticalLeaf(m_focusedView, direction)) {
      return *vertical;
    }
    const int column = m_layout->columnOf(m_focusedView);
    const int row = m_layout->rowOf(m_focusedView);
    if (column < 0 || row < 0) {
      return nullptr;
    }
    // A tab group is one unit of its column: focus steps past its hidden tabs and enters it at the tab it shows.
    const Column& lane = m_layout->columns()[static_cast<size_t>(column)];
    const auto at = static_cast<size_t>(row);
    if (direction > 0) {
      return unitEntry(lane, lane.tabs.unitEnd(at));
    }
    const size_t start = lane.tabs.unitStart(at);
    return direction < 0 && start > 0 ? unitEntry(lane, start - 1) : nullptr;
  }

  View* Workspace::preferRecentPeer(View* target) const {
    if (target == nullptr || m_group == nullptr) {
      return target;
    }
    const std::vector<View*> peers = m_layout->focusPeers(m_focusedView, target);
    // A single peer is the only window the move may land on, such as the tab a tabbed column shows.
    if (peers.size() == 1) {
      return peers.front();
    }
    if (peers.empty()) {
      return target;
    }
    for (const auto& entry : m_group->model().windows.registry().placementRoots()) {
      View* candidate = entry.get();
      if (candidate->mapped() && candidate->workspace() == this && std::ranges::find(peers, candidate) != peers.end()) {
        return candidate;
      }
    }
    return target;
  }

  View* Workspace::floatingFocusTarget(bool horizontal, int direction) const {
    if (m_focusedView == nullptr || direction == 0) {
      return nullptr;
    }
    std::vector<LayoutTarget> targets;
    for (View* view : m_floatingStack) {
      if (view->mapped()
          && !view->minimized()
          && !view->pinned()
          && !view->currentFullscreen()
          && !view->scheduledFullscreen()) {
        const wlr_box& geo = view->committedContentBox();
        targets.push_back({view, view->layoutX(), view->layoutY(), geo.width, geo.height});
      }
    }
    if (View* neighbor = directionalNeighbor(targets, m_focusedView, horizontal, direction)) {
      return neighbor;
    }
    // Cascaded windows overlap. When no edge neighbor exists, use centers to reach overlapping windows too.
    const auto source =
        std::ranges::find_if(targets, [this](const auto& target) { return target.view == m_focusedView; });
    if (source == targets.end()) {
      return nullptr;
    }
    View* best = nullptr;
    double bestDistance = std::numeric_limits<double>::max();
    for (const auto& candidate : targets) {
      const double dx = candidate.x + candidate.width / 2.0 - source->x - source->width / 2.0;
      const double dy = candidate.y + candidate.height / 2.0 - source->y - source->height / 2.0;
      if ((horizontal ? dx : dy) * direction <= 0) {
        continue;
      }
      const double distance = dx * dx + dy * dy;
      if (distance < bestDistance) {
        best = candidate.view;
        bestDistance = distance;
      }
    }
    return best;
  }

  View* Workspace::focusAdjacent(int direction) {
    if (m_layoutMode == LayoutMode::Floating) {
      return floatingFocusTarget(true, direction);
    }
    return preferRecentPeer(scrollingVertical() ? focusWithinLane(direction) : focusAlongStrip(direction));
  }

  View* Workspace::focusVertical(int direction) {
    if (m_layoutMode == LayoutMode::Floating) {
      return floatingFocusTarget(false, direction);
    }
    return preferRecentPeer(scrollingVertical() ? focusAlongStrip(direction) : focusWithinLane(direction));
  }

  View* Workspace::focusFirstColumn() const {
    const auto& columns = m_layout->columns();
    if (columns.empty()) {
      return nullptr;
    }
    return columnEntry(columns.front());
  }

  View* Workspace::focusLastColumn() const {
    const auto& columns = m_layout->columns();
    if (columns.empty()) {
      return nullptr;
    }
    return columnEntry(columns.back());
  }

  View* Workspace::focusReplacementForRemoval(const View* view) const {
    if (view == nullptr) {
      return nullptr;
    }

    const int columnIndex = m_layout->columnOf(view);
    const int rowIndex = m_layout->rowOf(view);
    const auto& columns = m_layout->columns();
    const auto mappedCandidate = [view](View* candidate) {
      return candidate != nullptr
          && candidate != view
          && candidate->mapped()
          && !candidate->minimized()
          && candidate->inputDelegate()->acceptsKeyboardFocus();
    };
    // A hidden tab stands for the tab its group shows.
    const auto shownTab = [this, &columns](View* candidate) {
      const int column = m_layout->columnOf(candidate);
      return column >= 0
          ? unitEntry(columns[static_cast<size_t>(column)], static_cast<size_t>(m_layout->rowOf(candidate)))
          : candidate;
    };

    if (View* parent = view->shellParent(); mappedCandidate(parent) && parent->workspace() == this) {
      return parent;
    }

    // Floating views have no layout successor: hand focus back to the most recently focused mapped view on this
    // workspace, since nothing else refocuses until a destroy-time fallback that unmap-only clients never reach.
    if (columnIndex < 0 || columnIndex >= static_cast<int>(columns.size())) {
      for (const auto& entry : m_group->model().windows.registry().placementRoots()) {
        if (View* candidate = shownTab(entry.get()); mappedCandidate(candidate) && candidate->workspace() == this) {
          return candidate;
        }
      }
      return nullptr;
    }

    const Column& lane = columns[static_cast<size_t>(columnIndex)];
    const auto at = static_cast<size_t>(rowIndex);
    // A tab leaving its group hands focus to the tab the group shows next: the one before it, or after it when it was
    // the first.
    if (const TabGroup* group = lane.tabs.groupAt(at); group != nullptr && group->count > 1) {
      const size_t next = group->active != at ? group->active : at > group->first ? at - 1 : at + 1;
      if (mappedCandidate(lane.views[next])) {
        return lane.views[next];
      }
    }
    for (int row = rowIndex - 1; row >= 0; --row) {
      if (View* candidate = unitEntry(lane, static_cast<size_t>(row)); mappedCandidate(candidate)) {
        return candidate;
      }
    }
    for (int row = rowIndex + 1; row < static_cast<int>(lane.views.size()); ++row) {
      if (View* candidate = unitEntry(lane, static_cast<size_t>(row)); mappedCandidate(candidate)) {
        return candidate;
      }
    }
    const auto recentInColumn = [&](int targetColumn) -> View* {
      const auto& members = columns[static_cast<size_t>(targetColumn)].views;
      for (const auto& entry : m_group->model().windows.registry().placementRoots()) {
        View* candidate = shownTab(entry.get());
        if (mappedCandidate(candidate) && std::ranges::find(members, candidate) != members.end()) {
          return candidate;
        }
      }
      return nullptr;
    };
    // Keep geometric column proximity, but preserve focus memory within that column. Row order is placement, not
    // history: closing a temporary neighboring column should return to the row the user was working in.
    for (int targetColumn = columnIndex - 1; targetColumn >= 0; --targetColumn) {
      if (View* candidate = recentInColumn(targetColumn)) {
        return candidate;
      }
    }
    for (int targetColumn = columnIndex + 1; targetColumn < static_cast<int>(columns.size()); ++targetColumn) {
      if (View* candidate = recentInColumn(targetColumn)) {
        return candidate;
      }
    }

    const auto current = std::ranges::find(m_views, view);
    if (current != m_views.end()) {
      for (auto candidate = std::make_reverse_iterator(current); candidate != m_views.rend(); ++candidate) {
        if (mappedCandidate(*candidate)) {
          return *candidate;
        }
      }
      for (auto candidate = std::next(current); candidate != m_views.end(); ++candidate) {
        if (mappedCandidate(*candidate)) {
          return *candidate;
        }
      }
    }
    return nullptr;
  }

  View* Workspace::cycleFocusTarget(int direction) const {
    std::vector<View*> ring;
    // A tab group is one stop, at the tab it shows.
    for (const Column& column : m_layout->columns()) {
      for (size_t row = 0; row < column.views.size(); row = column.tabs.unitEnd(row)) {
        ring.push_back(unitEntry(column, row));
      }
    }
    std::ranges::copy_if(m_floatingStack, std::back_inserter(ring), [](const View* view) {
      return !view->minimized();
    });
    if (ring.size() < 2) {
      return nullptr;
    }

    const auto focused = std::ranges::find(ring, m_focusedView);
    if (focused == ring.end()) {
      return direction > 0 ? ring.front() : ring.back();
    }
    const auto index = static_cast<std::ptrdiff_t>(focused - ring.begin());
    const auto count = static_cast<std::ptrdiff_t>(ring.size());
    const auto target = (index + direction % count + count) % count;
    return ring[static_cast<size_t>(target)];
  }

  void Workspace::toggleShowDesktop() {
    View* focus = m_focusedView;
    // The focused window goes last, so focus is handed on once instead of through every other window.
    std::vector<View*> views = m_views;
    if (const auto focused = std::ranges::find(views, focus); focused != views.end()) {
      std::rotate(focused, std::next(focused), views.end());
    }
    bool hid = false;
    for (View* view : views) {
      hid = (!view->minimized() && view->requestMinimize()) || hid;
    }
    if (hid) {
      m_showDesktopFocus = focus;
      return;
    }
    // Nothing left to hide: bring back every minimized window here, however it was minimized.
    // The newest is chosen first: restoring one window also restores its snap group, before the loop reaches it.
    View* latest = nullptr;
    std::vector<View*> restore;
    for (View* view : m_views) {
      if (!view->mapped() || !view->minimized()) {
        continue;
      }
      if (latest == nullptr || view->minimizeSerial() > latest->minimizeSerial()) {
        latest = view;
      }
      restore.push_back(view);
    }
    // Newest first undoes the hiding in reverse, so each tile finds the layout as it left it.
    std::ranges::sort(restore, std::greater{}, &View::minimizeSerial);
    for (View* view : restore) {
      view->setMinimized(false);
    }
    focus = m_showDesktopFocus.get();
    m_showDesktopFocus = nullptr;
    if (focus == nullptr || !focus->mapped() || focus->minimized() || focus->workspace() != this) {
      focus = m_focusedView != nullptr ? nullptr : latest;
    }
    if (focus != nullptr) {
      m_group->model().ports.focus->focusView(focus, FocusReason::Directional);
    }
  }

  bool Workspace::swapFocusedInCycle(int direction) {
    std::vector<View*> ring;
    for (const Column& column : m_layout->columns()) {
      ring.insert(ring.end(), column.views.begin(), column.views.end());
    }
    if (ring.size() < 2) {
      return false;
    }

    const auto focused = std::ranges::find(ring, m_focusedView);
    if (focused == ring.end()) {
      return false;
    }
    const auto index = static_cast<std::ptrdiff_t>(focused - ring.begin());
    const auto count = static_cast<std::ptrdiff_t>(ring.size());
    const auto target = (index + direction % count + count) % count;
    if (!m_layout->swapViews(m_focusedView, ring[static_cast<size_t>(target)])) {
      return false;
    }
    markArrange();
    ensureFocusedVisible();
    return true;
  }

  bool Workspace::swapFocusedInDirection(bool horizontal, int direction) {
    flushArrange();
    // Geometry only: the focus memory directional focus applies could pick a diagonal tile.
    std::vector<LayoutTarget> targets;
    for (const Column& column : m_layout->columns()) {
      for (View* view : column.views) {
        // A hidden tab shares the box of the tab on show, so only the one on show is a neighbor on screen.
        if (hiddenTab(column, view)) {
          continue;
        }
        const wlr_box box = m_layout->targetBox(view);
        targets.push_back({.view = view, .x = box.x, .y = box.y, .width = box.width, .height = box.height});
      }
    }
    View* target = directionalNeighbor(targets, m_focusedView, horizontal, direction);
    if (target == nullptr || !m_layout->swapViews(m_focusedView, target)) {
      return false;
    }
    markArrange();
    ensureFocusedVisible();
    return true;
  }

  bool Workspace::increaseMasterCount() {
    MasterStackLayout* master = masterLayout();
    if (master == nullptr || !master->promoteFromStack()) {
      return false;
    }
    markArrange();
    return true;
  }

  bool Workspace::decreaseMasterCount() {
    MasterStackLayout* master = masterLayout();
    if (master == nullptr || !master->demoteToStack()) {
      return false;
    }
    markArrange();
    return true;
  }

  bool Workspace::toggleDwindleSplit() {
    DwindleLayout* dwindle = dwindleLayout();
    if (dwindle == nullptr || !dwindle->toggleSplit(m_focusedView)) {
      return false;
    }
    markArrange();
    return true;
  }

  bool Workspace::moveLaneAlongStrip(int direction) {
    View* destination = focusAlongStrip(direction);
    if (destination == nullptr) {
      return false;
    }
    const int current = m_layout->columnOf(m_focusedView);
    const int target = m_layout->columnOf(destination);
    ColumnOps* ops = m_layout->columnOps();
    if (ops == nullptr || current < 0 || target < 0 || target >= static_cast<int>(m_layout->columns().size())) {
      return false;
    }
    ops->moveColumn(current, target);
    revealMovedFocusedColumn(current);
    markArrange();
    return true;
  }

  bool Workspace::consumeFocused(int direction) {
    flushArrange();
    ColumnOps* ops = m_layout->columnOps();
    if (ops == nullptr || !ops->consume(m_focusedView, direction)) {
      return false;
    }
    ensureFocusedVisible();
    markArrange();
    return true;
  }

  bool Workspace::consumeFromFocused(int direction) {
    ColumnOps* ops = m_layout->columnOps();
    if (ops == nullptr || !ops->consumeFrom(m_focusedView, direction)) {
      return false;
    }
    ensureFocusedVisible();
    markArrange();
    return true;
  }

  bool Workspace::expelFocused(int direction) {
    ColumnOps* ops = m_layout->columnOps();
    if (ops == nullptr) {
      return false;
    }
    // Expel splits the window out inside the layout, without a detach, so release the column-wide effect here.
    if (m_focusedView != nullptr) {
      m_focusedView->releaseColumnWideAloneEffect();
    }
    if (!ops->expel(m_focusedView, direction)) {
      return false;
    }
    ensureFocusedVisible();
    markArrange();
    return true;
  }

  bool Workspace::moveWithinLane(int direction) {
    flushArrange();
    ColumnOps* ops = m_layout->columnOps();
    if (ops == nullptr || !ops->moveViewVertical(m_focusedView, direction)) {
      return false;
    }
    markArrange();
    return true;
  }

  bool Workspace::moveFocusedColumn(int direction) {
    // Dwindle has no columns to carry, so a column move is the window move.
    if (dwindleLayout() != nullptr) {
      return (m_focusedView == nullptr || !m_focusedView->floating()) && moveFocusedHorizontal(direction);
    }
    return scrollingVertical() ? moveWithinLane(direction) : moveLaneAlongStrip(direction);
  }

  bool Workspace::moveFocusedHorizontal(int direction) {
    if (m_focusedView != nullptr && m_focusedView->floating()) {
      return m_focusedView->moveFloatingToEdge(direction < 0 ? WLR_EDGE_LEFT : WLR_EDGE_RIGHT);
    }
    if (DwindleLayout* dwindle = dwindleLayout()) {
      if (!dwindle->moveView(m_focusedView, true, direction)) {
        return false;
      }
      markArrange();
      return true;
    }
    if (scrollingVertical()) {
      return moveWithinLane(direction);
    }
    return expelFocused(direction) || consumeFocused(direction);
  }

  bool Workspace::moveFocusedVertical(int direction) {
    if (m_focusedView != nullptr && m_focusedView->floating()) {
      return m_focusedView->moveFloatingToEdge(direction < 0 ? WLR_EDGE_TOP : WLR_EDGE_BOTTOM);
    }
    return scrollingVertical() ? moveLaneAlongStrip(direction) : moveWithinLane(direction);
  }

  bool Workspace::moveFocusedColumnFirst() {
    if (m_focusedView == nullptr) {
      return false;
    }
    const int current = m_layout->columnOf(m_focusedView);
    if (current <= 0) {
      return false;
    }
    ColumnOps* ops = m_layout->columnOps();
    if (ops == nullptr) {
      return false;
    }
    ops->moveColumn(current, 0);
    revealMovedFocusedColumn(current);
    markArrange();
    return true;
  }

  bool Workspace::moveFocusedColumnLast() {
    if (m_focusedView == nullptr) {
      return false;
    }
    const int current = m_layout->columnOf(m_focusedView);
    const int last = static_cast<int>(m_layout->columns().size()) - 1;
    ColumnOps* ops = m_layout->columnOps();
    if (ops == nullptr || current < 0 || current >= last) {
      return false;
    }
    ops->moveColumn(current, last);
    revealMovedFocusedColumn(current);
    markArrange();
    return true;
  }

  std::optional<std::array<int, 2>> Workspace::focusedFloatingAxis(bool width) const {
    View* view = m_focusedView;
    return view != nullptr ? view->floatingAxisBasis(width) : std::nullopt;
  }

  std::optional<double> Workspace::focusedFloatingFraction(bool width) const {
    return m_focusedView != nullptr ? m_focusedView->floatingFraction(width) : std::nullopt;
  }

  bool
  Workspace::resizeFocusedFloating(const std::optional<double>& widthFrac, const std::optional<double>& heightFrac) {
    View* view = m_focusedView;
    return view != nullptr && view->resizeFloatingFractions(widthFrac, heightFrac);
  }

  bool Workspace::cycleFocusedWidth(int direction) {
    if (m_focusedView != nullptr && m_focusedView->floating()) {
      const auto axis = focusedFloatingAxis(true);
      if (!axis) {
        return false;
      }
      const auto presets = boundedPresets(m_layoutConfig.extentPresets, 1.0);
      const double current = presetSnappedFraction(presets, (*axis)[0], (*axis)[1]);
      return resizeFocusedFloating(nextFractionPreset(presets, current, direction), std::nullopt);
    }
    if (m_focusedView != nullptr && m_focusedView->maximizedToEdges()) {
      m_focusedView->setMaximizedToEdges(false);
    }
    const int column = m_layout->columnOf(m_focusedView);
    ColumnOps* ops = m_layout->columnOps();
    if (ops == nullptr || !ops->cycleWidth(column, direction)) {
      return false;
    }
    m_focusedView->setMaximizedState(false);
    reevaluateFocusedColumn();
    markArrange();
    return true;
  }

  bool Workspace::cycleFocusedHeight(int direction) {
    if (m_focusedView != nullptr && m_focusedView->floating()) {
      const auto axis = focusedFloatingAxis(false);
      if (!axis) {
        return false;
      }
      const auto presets = boundedPresets(m_layoutConfig.extentPresets, 1.0);
      const double current = presetSnappedFraction(presets, (*axis)[0], (*axis)[1]);
      return resizeFocusedFloating(std::nullopt, nextFractionPreset(presets, current, direction));
    }
    if (m_focusedView != nullptr && m_focusedView->maximizedToEdges()) {
      m_focusedView->setMaximizedToEdges(false);
    }
    ColumnOps* ops = m_layout->columnOps();
    if (ops == nullptr) {
      return false;
    }
    if (!cycleFractionPreset(
            m_layoutConfig.extentPresets, ops->heightFraction(m_focusedView), direction,
            [&](double fraction) { return ops->setHeightFraction(m_focusedView, fraction); },
            [&] { return ops->heightFraction(m_focusedView); }
        )) {
      return false;
    }
    m_focusedView->setMaximizedState(false);
    ensureFocusedVisible();
    markArrange();
    return true;
  }

  bool Workspace::setFocusedWidth(double fraction) {
    if (m_focusedView != nullptr && m_focusedView->floating()) {
      return resizeFocusedFloating(std::clamp(fraction, 0.1, 1.0), std::nullopt);
    }
    if (m_focusedView != nullptr && m_focusedView->maximizedToEdges()) {
      m_focusedView->setMaximizedToEdges(false);
    }
    const int column = m_layout->columnOf(m_focusedView);
    ColumnOps* ops = m_layout->columnOps();
    if (ops == nullptr || !ops->setWidthFraction(column, fraction)) {
      return false;
    }
    m_focusedView->setMaximizedState(false);
    reevaluateFocusedColumn();
    markArrange();
    return true;
  }

  bool Workspace::setFocusedHeight(double fraction) {
    if (m_focusedView != nullptr && m_focusedView->floating()) {
      return resizeFocusedFloating(std::nullopt, std::clamp(fraction, 0.1, 1.0));
    }
    if (m_focusedView != nullptr && m_focusedView->maximizedToEdges()) {
      m_focusedView->setMaximizedToEdges(false);
    }
    ColumnOps* ops = m_layout->columnOps();
    if (ops == nullptr || !ops->setHeightFraction(m_focusedView, fraction)) {
      return false;
    }
    m_focusedView->setMaximizedState(false);
    ensureFocusedVisible();
    markArrange();
    return true;
  }

  bool Workspace::centerFocusedColumn() {
    ScrollingLayout* scrolling = scrollingLayout();
    if (scrolling == nullptr || m_focusedView == nullptr) {
      return false;
    }
    const int column = scrolling->columnOf(m_focusedView);
    if (!scrolling->centerColumn(column, scrollViewportExtent())) {
      return false;
    }
    markArrange();
    return true;
  }

  bool Workspace::modifyFocusedWidth(double delta) {
    if (m_focusedView != nullptr && m_focusedView->floating()) {
      if (const auto current = focusedFloatingFraction(true)) {
        return resizeFocusedFloating(std::clamp(*current + delta, 0.1, 1.0), std::nullopt);
      }
      return false;
    }
    const int column = m_layout->columnOf(m_focusedView);
    ColumnOps* ops = m_layout->columnOps();
    if (column < 0 || ops == nullptr) {
      return false;
    }
    // Clamp here, not in the layouts: ScrollingLayout clamps internally but
    // DwindleLayout does not, and both must land in [0.1, the layout's ceiling].
    return setFocusedWidth(std::clamp(ops->widthFraction(column) + delta, 0.1, m_layout->maxExtentFraction()));
  }

  bool Workspace::modifyFocusedHeight(double delta) {
    if (m_focusedView != nullptr && m_focusedView->floating()) {
      if (const auto current = focusedFloatingFraction(false)) {
        return resizeFocusedFloating(std::nullopt, std::clamp(*current + delta, 0.1, 1.0));
      }
      return false;
    }
    // Clamp here, not in the layouts: DwindleLayout does not clamp the overall
    // fraction, and every layout must land in [0.1, 1.0].
    ColumnOps* ops = m_layout->columnOps();
    return setFocusedHeight(std::clamp((ops != nullptr ? ops->heightFraction(m_focusedView) : 1.0) + delta, 0.1, 1.0));
  }

  bool Workspace::resizeFocusedEdge(uint32_t edges, double delta) {
    if (m_focusedView == nullptr) {
      return false;
    }
    const bool horizontal = (edges & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0;
    const bool vertical = (edges & (WLR_EDGE_TOP | WLR_EDGE_BOTTOM)) != 0;
    if (horizontal == vertical) {
      // One axis exactly: a corner or an empty mask is not something this action
      // can express, so refuse instead of half-applying it.
      return false;
    }
    View* view = m_focusedView;
    if (view->floating()) {
      // No arrange here: it would re-clamp the float against the client's pre-resize committed size.
      view->resizeFloatingEdge(edges, delta);
      return true;
    }
    // Resolve the edges and open the session before anything is mutated: a layout
    // that offers no boundary here, or cannot start the resize, must leave the
    // window exactly as it was, including its maximize-to-edges state.
    const uint32_t resolved = m_layout->sanitizeResizeEdges(view, edges);
    if (resolved == 0) {
      return false;
    }
    const wlr_box usable = tiledArea();
    std::unique_ptr<ResizeGrab> session = m_layout->beginResize(view, resolved, usable);
    if (session == nullptr) {
      return false;
    }
    if (view->maximizedToEdges()) {
      view->setMaximizedToEdges(false);
    }
    // A left or top edge travels against the axis, so growing from there moves in
    // the negative direction. The session applies one total delta from the state
    // it opened with, exactly like a single pointer move during a drag.
    const bool outwardNegative = (resolved & (WLR_EDGE_LEFT | WLR_EDGE_TOP)) != 0;
    const double pixels = delta * (horizontal ? usable.width : usable.height);
    const double travel = outwardNegative ? -pixels : pixels;
    session->applyDelta(horizontal ? travel : 0.0, horizontal ? 0.0 : travel, usable);
    view->setMaximizedState(false);
    reevaluateFocusedColumn();
    markArrange();
    return true;
  }

  bool Workspace::toggleFocusedFullWidth() {
    // Only scrolling columns can overhang the viewport; widening a split tile would squash its siblings.
    if (m_layoutMode != LayoutMode::Scrolling && m_focusedView != nullptr && !m_focusedView->floating()) {
      return toggleFocusedMaximizedToEdges();
    }
    if (m_focusedView != nullptr && m_focusedView->maximizedToEdges()) {
      m_focusedView->setMaximizedToEdges(false);
    }
    if (m_focusedView != nullptr && m_focusedView->mapped() && m_focusedView->floating()) {
      // A float owns no column, so the full-width analogue is filling the usable
      // area, matching what default_maximize gives a float at map time.
      // Fullscreen already covers the output and owns the geometry: toggling
      // under it would capture a fullscreen-sized restore box and leave the
      // maximized flag inverted once fullscreen is dropped.
      if (m_focusedView->scheduledFullscreen()) {
        return false;
      }
      m_focusedView->toggleMaximized();
      return true;
    }
    const int column = m_layout->columnOf(m_focusedView);
    ColumnOps* ops = m_layout->columnOps();
    if (column < 0 || ops == nullptr) {
      return false;
    }
    const bool fullWidth = ops->toggleFullWidth(column);
    m_focusedView->setMaximizedState(fullWidth);
    reevaluateFocusedColumn();
    // Arrange now, so the new size joins the queued state configure instead of following it as a second one.
    markArrange();
    flushArrange();
    return true;
  }

  bool Workspace::toggleFocusedMaximizedToEdges() {
    if (m_focusedView == nullptr || !m_focusedView->mapped()) {
      return false;
    }
    m_focusedView->toggleMaximizedToEdges();
    return true;
  }

  bool Workspace::toggleFocusedFullscreen() {
    if (m_focusedView == nullptr || !m_focusedView->mapped()) {
      return false;
    }

    View* target = m_focusedView;
    if (!target->pinned()
        && !target->scheduledFullscreen()
        && !(target->floating() && floatingLayerRaised())
        && !liftedAboveFullscreen(target)
        && m_group != nullptr
        && m_group->output() != nullptr) {
      const wlr_box outputBox = m_group->output()->layoutBox();
      const wlr_box focusedBox = target->presentedBox();
      wlr_box focusedVisible{};
      if (wlr_box_intersection(&focusedVisible, &focusedBox, &outputBox)) {
        // A newly mapped window can own focus while an older fullscreen window
        // still covers it from the higher fullscreen scene layer. In that
        // state the action follows what the user can see: leave the obscuring
        // fullscreen instead of fullscreening the hidden focused window.
        wlr_scene_node* fullscreenNode = nullptr;
        wl_list_for_each_reverse(fullscreenNode, &m_fullscreenTree->children, link) {
          SceneNode* sceneNode = sceneNodeFrom(fullscreenNode->data);
          if (sceneNode == nullptr || sceneNode->kind != SceneNodeKind::View) {
            continue;
          }
          auto* candidate = static_cast<View*>(sceneNode);
          if (candidate == target
              || !candidate->mapped()
              || !candidate->onActiveWorkspace()
              || !candidate->scheduledFullscreen()) {
            continue;
          }
          const wlr_box fullscreenBox{
              .x = candidate->layoutX() + m_slideOffsetX,
              .y = candidate->layoutY() + m_slideOffsetY,
              .width = outputBox.width,
              .height = outputBox.height,
          };
          wlr_box obscured{};
          if (wlr_box_intersection(&obscured, &fullscreenBox, &focusedVisible)
              && obscured.x == focusedVisible.x
              && obscured.y == focusedVisible.y
              && obscured.width == focusedVisible.width
              && obscured.height == focusedVisible.height) {
            target = candidate;
            break;
          }
        }
      }
    }

    target->toggleFullscreen();
    return true;
  }

  bool Workspace::setFocusedColumnTabbed(std::optional<bool> tabbed) {
    TabbedContainers* containers = m_layout->tabbedContainers();
    View* view = m_focusedView;
    const int column = containers != nullptr && view != nullptr && view->tiled() ? m_layout->columnOf(view) : -1;
    if (column < 0) {
      return false;
    }
    const bool grouped = tabGroupOf(m_layout->columns()[static_cast<size_t>(column)], view) != nullptr;
    if (!containers->setTabbed(view, tabbed.value_or(!grouped))) {
      return false;
    }
    reevaluateFocusedColumn();
    markArrange();
    return true;
  }

  bool Workspace::moveFocusedTab(int direction) {
    TabbedContainers* containers = m_layout->tabbedContainers();
    if (containers == nullptr || m_focusedView == nullptr || !m_focusedView->tiled()) {
      return false;
    }
    if (!containers->moveTab(m_focusedView, direction)) {
      return false;
    }
    markArrange();
    return true;
  }

  bool Workspace::setFocusedTabBar(std::optional<bool> shown) {
    TabbedContainers* containers = m_layout->tabbedContainers();
    if (containers == nullptr || m_focusedView == nullptr || !m_focusedView->tiled()) {
      return false;
    }
    if (!containers->setTabBar(m_focusedView, shown)) {
      return false;
    }
    // The tabs grow into the bar's space, or give it back.
    markArrange();
    return true;
  }

  bool Workspace::toggleFocusedFloating() {
    if (m_focusedView == nullptr || !m_focusedView->mapped()) {
      return false;
    }
    m_focusedView->toggleFloating();
    return true;
  }

  void Workspace::ensureFocusedVisible() {
    ScrollingLayout* scrolling = scrollingLayout();
    if (scrolling == nullptr || m_group == nullptr || m_group->output() == nullptr) {
      return;
    }
    scrolling->ensureVisible(scrolling->columnOf(m_focusedView), scrollViewportExtent());
  }

  void Workspace::activateFocusedColumn() {
    ScrollingLayout* scrolling = scrollingLayout();
    if (scrolling == nullptr || m_group == nullptr || m_group->output() == nullptr) {
      return;
    }
    scrolling->activateColumn(scrolling->columnOf(m_focusedView), scrollViewportExtent());
  }

  void Workspace::reevaluateFocusedColumn() {
    ScrollingLayout* scrolling = scrollingLayout();
    if (scrolling == nullptr || m_group == nullptr || m_group->output() == nullptr) {
      return;
    }
    scrolling->reevaluateColumn(scrolling->columnOf(m_focusedView), scrollViewportExtent());
  }

  void Workspace::revealMovedFocusedColumn(int previousColumn) {
    ScrollingLayout* scrolling = scrollingLayout();
    if (scrolling == nullptr || m_group == nullptr || m_group->output() == nullptr) {
      return;
    }
    scrolling->activateColumn(scrolling->columnOf(m_focusedView), scrollViewportExtent(), previousColumn);
  }

  void Workspace::noteRemovalOfFocusedColumn(int columnIndex) {
    if (ScrollingLayout* scrolling = scrollingLayout()) {
      scrolling->noteRemovalOfFocusedColumn(columnIndex);
    }
  }

  void Workspace::snapVisible(const View* view) {
    ScrollingLayout* scrolling = scrollingLayout();
    if (scrolling == nullptr || m_group == nullptr || m_group->output() == nullptr) {
      return;
    }
    scrolling->snapVisible(scrolling->columnOf(view), scrollViewportExtent());
  }

  double Workspace::scrollFractionToReveal(const View* view) const {
    const ScrollingLayout* scrolling = scrollingLayout();
    if (scrolling == nullptr || m_group == nullptr || m_group->output() == nullptr) {
      return 0.0;
    }
    const int column = scrolling->columnOf(view);
    return scrolling->scrollAmountToEnsureVisible(column, scrollViewportExtent());
  }

  void Workspace::applyVisibility() {
    for (View* view : m_views) {
      if (view->pinned()) {
        continue;
      }
      view->setOnActiveWorkspace(m_active);
      // Persistent resting state: an inactive workspace keeps its nodes disabled so the shared scene never renders them
      // on any output. Active (and in-transition) views are enabled + clipped to their home output by
      // syncViewPresentation (arrange / slide).
      if (!m_active && !m_inSwitchTransition) {
        view->setNodeEnabled(false);
      }
    }
  }

  bool Workspace::isSwitchTransitionView(const View* view) const {
    return std::ranges::find(m_switchViews, view) != m_switchViews.end();
  }

  void Workspace::beginSwitchTransition() {
    m_inSwitchTransition = true;
    wlr_box clip{};
    if (m_group != nullptr && m_group->output() != nullptr) {
      wlr_output_layout_get_box(m_group->model().screens.layout(), m_group->output()->wlr(), &clip);
    }
    const wlr_box* usedClip = clip.width > 0 && clip.height > 0 ? &clip : nullptr;
    if (m_tree != nullptr) {
      wlr_scene_tree_set_clip(m_tree, usedClip);
    }
    if (m_fullscreenTree != nullptr) {
      wlr_scene_tree_set_clip(m_fullscreenTree, usedClip);
    }
    m_switchViews.clear();
    for (View* view : m_views) {
      if (!view->pinned() && view->mapped() && (view->sceneTree()->node.enabled || !m_active)) {
        m_switchViews.push_back(view);
        view->syncOverBlack();
      }
    }
  }

  void Workspace::showSwitchViews() {
    for (View* view : m_switchViews) {
      if (!m_active) {
        view->setNodeEnabled(true);
      }
    }
  }

  void Workspace::sendSwitchFrameDone(timespec* now) const {
    for (View* view : m_switchViews) {
      if (!view->suspended()) {
        view->forEachSurface(
            [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* userData) {
              wlr_surface_send_frame_done(surface, static_cast<timespec*>(userData));
            },
            now
        );
      }
    }
  }

  void Workspace::setSlideOffset(double x, double y) {
    m_slideOffsetX = static_cast<int>(std::lround(x));
    m_slideOffsetY = static_cast<int>(std::lround(y));
    if (m_tree != nullptr) {
      wlr_scene_node_set_position(&m_tree->node, m_slideOffsetX, m_slideOffsetY);
    }
    if (m_fullscreenTree != nullptr) {
      wlr_scene_node_set_position(&m_fullscreenTree->node, m_slideOffsetX, m_slideOffsetY);
    }
    for (View* view : m_views) {
      if (!view->pinned() && view->mapped()) {
        syncViewPresentation(view);
      }
    }
    syncCloseSnapshots();
  }

  void Workspace::endSwitchTransition() {
    // Put every view back at its resting position while transition visibility is still active: an inactive workspace
    // deliberately skips presentation sync once m_inSwitchTransition is cleared.
    setSlideOffset(0, 0);
    if (m_tree != nullptr) {
      wlr_scene_tree_set_clip(m_tree, nullptr);
    }
    if (m_fullscreenTree != nullptr) {
      wlr_scene_tree_set_clip(m_fullscreenTree, nullptr);
    }
    m_inSwitchTransition = false;
    for (View* view : m_switchViews) {
      view->setFadeAlpha(1.0F);
      view->syncOverBlack();
    }
    m_switchViews.clear();
    applyVisibility();
    if (m_group != nullptr) {
      m_group->model().ports.activity->scheduleSuspensionSync();
    }
    syncCloseSnapshots();
    // setSlideOffset() refreshes visibility and clips, but it does not move tiled scene nodes to their
    // authoritative horizontal strip positions. Reconcile after an interrupted switch so a fullscreen column cannot
    // remain off-screen.
    if (m_active) {
      markArrange(false);
    }
  }

  void Workspace::overrideLayoutMode(LayoutMode mode) {
    m_layoutModeOverride = mode;
    ResolvedLayoutConfig copy = m_layoutConfig;
    copy.mode = mode;
    applyLayoutConfig(std::move(copy));
  }

  void Workspace::rename(std::string name, size_t index, bool named) {
    bool changed = false;
    if (m_name != name) {
      m_name = std::move(name);
      wlr_ext_workspace_handle_v1_set_name(m_handle, m_name.c_str());
      changed = true;
    }
    if (m_named != named) {
      m_named = named;
      changed = true;
    }
    if (m_index != index) {
      m_index = index;
      const uint32_t coords[1] = {static_cast<uint32_t>(m_index)};
      wlr_ext_workspace_handle_v1_set_coordinates(m_handle, coords, 1);
      changed = true;
    }
    if (changed) {
      m_group->model().ports.events->workspacesChanged();
    }
  }

  void Workspace::applyLayoutConfig(ResolvedLayoutConfig layoutConfig) {
    const bool centerFocusedChanged = m_layoutConfig.scrolling.centerFocused != layoutConfig.scrolling.centerFocused;
    const bool strutsChanged = m_layoutConfig.struts != layoutConfig.struts;
    const bool directionChanged = m_layoutConfig.scrolling.direction != layoutConfig.scrolling.direction;
    // When moving to/from scrolling, the current extents are remembered/restored.
    // These flags check whether those operations are required.
    const bool isMovingFromScroll =
        (m_layoutMode == LayoutMode::Scrolling && layoutConfig.mode != LayoutMode::Scrolling);
    const bool isMovingToScroll = (m_layoutMode != LayoutMode::Scrolling && layoutConfig.mode == LayoutMode::Scrolling);
    const bool fromFloating = m_layoutMode == LayoutMode::Floating;
    m_layoutConfig = std::move(layoutConfig);
    // The event payload is built when the idle runs, so scheduling here reports the mode this call installs, whether
    // it reconfigures the existing layout or replaces it below.
    m_group->model().ports.events->workspacesChanged();
    if (m_layout != nullptr && m_layout->mode() == m_layoutConfig.mode) {
      m_layout->setConfig(&m_layoutConfig);
      m_layout->setConstraints(&viewLayoutConstraints);
      if (ScrollingLayout* scrolling = scrollingLayout(); scrolling != nullptr) {
        const int focusedColumn = m_focusedView != nullptr ? scrolling->columnOf(m_focusedView) : -1;
        const bool reconcile = centerFocusedChanged || strutsChanged || directionChanged;
        if (reconcile && focusedColumn >= 0) {
          scrolling->reconcileFocusedColumn(focusedColumn, scrollViewportExtent());
        } else if (reconcile) {
          clampScrollToRange();
        }
      }
      markArrange(true);
      return;
    }
    // The members leave one layout and join another; the next arrange carries them there from their current boxes.
    endLayoutMotion();
    // Remember each column's extent on its leading view; the other members join the new layout without one.
    if (isMovingFromScroll) {
      for (const Column& column : scrollingLayout()->columns()) {
        for (View* view : column.views) {
          view->m_savedExtent.clear();
        }
        if (!column.views.empty()) {
          column.views.front()->m_savedExtent.setFraction(
              column.savedWidthFrac > 0 ? column.savedWidthFrac : column.widthFrac
          );
        }
      }
    }
    std::vector<View*> tiledViews;
    for (View* view : m_views) {
      if (m_layout != nullptr && m_layout->columnOf(view) >= 0) {
        tiledViews.push_back(view);
      }
    }
    if (m_layoutConfig.mode == LayoutMode::Floating) {
      for (View* view : tiledViews) {
        view->floatForLayout();
      }
      tiledViews.clear();
    } else {
      for (View* view : tiledViews) {
        m_layout->removeView(view);
      }
    }
    m_layoutMode = m_layoutConfig.mode;
    m_layout = createLayout(m_layoutMode);
    m_layout->setConfig(&m_layoutConfig);
    m_layout->setConstraints(&viewLayoutConstraints);
    for (View* view : tiledViews) {
      m_layout->insertView(view, static_cast<int>(m_layout->columns().size()));
    }
    if (fromFloating) {
      const auto floats = m_floatingStack;
      for (View* view : floats) {
        if (view->layoutFloated() && view->floating() && !view->pinned() && view->mapped()) {
          view->setFloating(false, false);
        }
      }
    }
    // A Free desktop can turn title bars on (View::titleBarModeFor).
    for (View* view : allViews()) {
      view->refreshTitleBar();
    }
    // Restore previous extents
    if (isMovingToScroll) {
      ScrollingLayout* scrolling = scrollingLayout();
      for (int i = 0; i < static_cast<int>(scrolling->columns().size()); ++i) {
        View* view = scrolling->columns()[static_cast<size_t>(i)].views.front();
        view->m_savedExtent.applyTo(*scrolling, i, scrollViewportExtent());
        view->m_savedExtent.clear();
      }
      if (m_focusedView != nullptr) {
        scrolling->ensureVisible(scrolling->columnOf(m_focusedView), scrollViewportExtent());
      }
    }
    for (View* view : m_views) {
      view->refreshStateRuleEffects();
    }
    markArrange();
  }

  WorkspaceGroup::WorkspaceGroup(const ModelContext& model, Output& output) : m_model(model), m_output(&output) {
    m_model.animation.add(*this);
    wlr_ext_workspace_manager_v1* manager = m_model.protocols.workspaces;
    m_handle = wlr_ext_workspace_group_handle_v1_create(manager, kGroupCaps);
    m_handle->data = this;
    wlr_ext_workspace_group_handle_v1_output_enter(m_handle, m_output->wlr());

    const OutputIdentity identity = m_output->identity();
    m_workspaceAxis = resolveWorkspaceAxis(config(), identity);
    auto resolved = resolveWorkspacesForOutput(config(), identity);
    m_dynamic = resolved.dynamic;
    m_omittedConfiguredNames = resolved.omittedNamed;
    if (m_omittedConfiguredNames > 0) {
      kLog.error(
          "{} named workspace declarations matching {} exceed the output limit and were omitted",
          m_omittedConfiguredNames, identity.connector.empty() ? "output" : identity.connector
      );
    }
    const size_t count = resolved.workspaces.size();
    m_workspaces.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      m_workspaces.push_back(createConfiguredWorkspace(std::move(resolved.workspaces[i]), i));
    }

    activate(m_workspaces.front().get());
    kLog.info(
        "workspace group for {} with {} workspaces", identity.connector.empty() ? "output" : identity.connector, count
    );
  }

  WorkspaceGroup::~WorkspaceGroup() {
    m_model.animation.remove(*this);
    slideFinish();
    // No tick follows the unregister: a slide that ends here sends its idle line now.
    if (m_output->wlr() != nullptr && std::exchange(m_slideEventPending, false)) {
      m_model.ports.events->workspaceSlid(*this, static_cast<double>(m_model.animation.clockMsec()));
    }
    m_active = nullptr;
    m_previous = nullptr;
    if (m_handle != nullptr && m_output != nullptr && m_output->wlr() != nullptr) {
      wlr_ext_workspace_group_handle_v1_output_leave(m_handle, m_output->wlr());
    }
    m_workspaces.clear();
    if (m_handle != nullptr) {
      if (m_handle->data == this) {
        m_handle->data = nullptr;
      }
      wlr_ext_workspace_group_handle_v1_destroy(m_handle);
      m_handle = nullptr;
    }
    m_model.ports.events->workspacesChanged();
  }
  std::string WorkspaceGroup::nextWorkspaceId() {
    const std::string_view connector = m_output->identity().connector;
    return std::format("{}:{}", connector.empty() ? "output" : connector, m_nextHandleSerial++);
  }

  std::unique_ptr<Workspace> WorkspaceGroup::createConfiguredWorkspace(ResolvedWorkspace workspace, size_t index) {
    wlr_ext_workspace_manager_v1* manager = m_model.protocols.workspaces;
    std::string id = nextWorkspaceId();
    wlr_ext_workspace_handle_v1* handle = wlr_ext_workspace_handle_v1_create(manager, id.c_str(), kWorkspaceCaps);
    // Group construction and the dynamic append/prepend/insert paths all funnel through here, and the payload is read
    // at idle time, after the caller has pushed the workspace into the list.
    m_model.ports.events->workspacesChanged();
    return std::make_unique<Workspace>(
        *this, handle, std::move(id), std::move(workspace.name), index, workspace.named, std::move(workspace.layout)
    );
  }

  Workspace* WorkspaceGroup::appendDynamicWorkspace() {
    const size_t index = m_workspaces.size();
    std::string name = std::to_string(index + 1);
    const OutputIdentity identity = m_output->identity();
    ResolvedLayoutConfig layout = resolveUnnamedWorkspaceLayout(config(), identity, index);
    auto workspace = createConfiguredWorkspace({std::move(name), false, std::move(layout)}, index);
    Workspace* result = workspace.get();
    m_workspaces.push_back(std::move(workspace));
    return result;
  }

  Workspace* WorkspaceGroup::prependDynamicWorkspace() {
    const std::string name = "1";
    const OutputIdentity identity = m_output->identity();
    ResolvedLayoutConfig layout = resolveUnnamedWorkspaceLayout(config(), identity, 0);
    auto workspace = createConfiguredWorkspace({name, false, std::move(layout)}, 0);
    Workspace* result = workspace.get();
    m_workspaces.insert(m_workspaces.begin(), std::move(workspace));
    return result;
  }

  void WorkspaceGroup::refreshWorkspaceMetadata() {
    for (size_t index = 0; index < m_workspaces.size(); ++index) {
      Workspace* workspace = m_workspaces[index].get();
      const bool named = workspace->named();
      const std::string name = named ? workspace->name() : std::to_string(index + 1);
      ResolvedLayoutConfig layout = workspaceLayout(*workspace, index);
      // Keep a runtime layout switch across structural changes to a dynamic
      // group, while allowing numeric workspace rules to follow the new index.
      if (const std::optional<LayoutMode> overrideMode = workspace->layoutModeOverride()) {
        layout.mode = *overrideMode;
      }
      if (workspace->layoutConfig() != layout) {
        workspace->applyLayoutConfig(std::move(layout));
      }
      if (workspace->name() != name || workspace->index() != index) {
        workspace->rename(name, index, named);
      }
    }
    if (m_previous == m_active) {
      m_previous = nullptr;
    }
  }

  Workspace* WorkspaceGroup::insertDynamicWorkspace(size_t index) {
    if (!m_dynamic || m_output == nullptr || m_output->wlr() == nullptr || m_workspaces.size() >= kMaxWorkspaces) {
      return nullptr;
    }
    index = std::min(index, m_workspaces.size());
    const std::string name = std::to_string(index + 1);
    const OutputIdentity identity = m_output->identity();
    ResolvedLayoutConfig layout = resolveUnnamedWorkspaceLayout(config(), identity, index);
    auto workspace = createConfiguredWorkspace({name, false, std::move(layout)}, index);
    Workspace* result = workspace.get();
    m_workspaces.insert(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index), std::move(workspace));
    refreshWorkspaceMetadata();
    m_model.ports.overview->onWorkspaceInventoryChanged(this);
    return result;
  }

  bool WorkspaceGroup::moveActiveWorkspace(int direction) {
    if (m_active == nullptr || direction == 0) {
      return false;
    }
    const auto target = static_cast<std::ptrdiff_t>(m_active->index()) + direction;
    return target >= 0 && moveWorkspace(m_active, static_cast<size_t>(target));
  }

  bool WorkspaceGroup::moveWorkspace(Workspace* workspace, size_t target) {
    if (workspace == nullptr || m_workspaces.size() < 2 || m_output == nullptr || target >= m_workspaces.size()) {
      return false;
    }
    const size_t index = workspace->index();
    if (index == target) {
      return false;
    }
    if (m_dynamic) {
      if (target > index) {
        const bool targetIsTrailingEmpty = target == m_workspaces.size() - 1
            && !m_workspaces[target]->named()
            && !m_workspaces[target]->hasViews();
        if (targetIsTrailingEmpty) {
          return false;
        }
      } else if (config().workspaces.emptyAbove) {
        const bool targetIsLeadingEmpty = target == 0 && !m_workspaces[0]->named() && !m_workspaces[0]->hasViews();
        if (targetIsLeadingEmpty) {
          return false;
        }
      }
    }
    slideFinish();
    const auto first = m_workspaces.begin();
    const auto from = first + static_cast<std::ptrdiff_t>(index);
    const auto to = first + static_cast<std::ptrdiff_t>(target);
    if (target > index) {
      std::rotate(from, from + 1, to + 1);
    } else {
      std::rotate(to, from, from + 1);
    }
    if (m_dynamic) {
      reconcileDynamic();
      return true;
    }
    for (size_t slot = std::min(index, target); slot <= std::max(index, target); ++slot) {
      Workspace* moved = m_workspaces[slot].get();
      const bool named = moved->named();
      const std::string name = named ? moved->name() : std::to_string(slot + 1);
      ResolvedLayoutConfig layout = workspaceLayout(*moved, slot);
      if (const std::optional<LayoutMode> overrideMode = moved->layoutModeOverride()) {
        layout.mode = *overrideMode;
      }
      if (moved->layoutConfig() != layout) {
        moved->applyLayoutConfig(std::move(layout));
      }
      moved->rename(name, slot, named);
    }
    m_model.ports.overview->onWorkspaceInventoryChanged(this);
    return true;
  }

  void WorkspaceGroup::reconcileDynamicNames(const std::vector<ResolvedWorkspace>& resolved) {
    std::vector<std::string> desired;
    desired.reserve(resolved.size());
    for (const ResolvedWorkspace& workspace : resolved) {
      if (workspace.named) {
        desired.push_back(workspace.name);
      }
    }

    std::vector<std::string> claimed;
    claimed.reserve(desired.size());
    for (const auto& workspace : m_workspaces) {
      if (workspace->displacedWorkspace() || !workspace->named()) {
        continue;
      }
      const bool wanted = std::ranges::find(desired, workspace->name()) != desired.end();
      const bool duplicate = std::ranges::find(claimed, workspace->name()) != claimed.end();
      if (wanted && !duplicate) {
        claimed.push_back(workspace->name());
        continue;
      }
      workspace->rename(std::to_string(workspace->index() + 1), workspace->index(), false);
    }

    // Declarations added during a live reload enter at the top of
    // the dynamic list. Preserve declaration order among names added together,
    // and keep the optional leading unnamed sentinel first.
    for (const std::string& entry : std::views::reverse(desired)) {
      if (std::ranges::find(claimed, entry) != claimed.end()) {
        continue;
      }

      if (m_workspaces.size() >= kMaxWorkspaces) {
        Workspace* leadingSentinel = nullptr;
        if (config().workspaces.emptyAbove
            && !m_workspaces.empty()
            && !m_workspaces.front()->named()
            && !m_workspaces.front()->hasViews()) {
          leadingSentinel = m_workspaces.front().get();
        }
        Workspace* trailingSentinel = nullptr;
        if (!m_workspaces.empty() && !m_workspaces.back()->named() && !m_workspaces.back()->hasViews()) {
          trailingSentinel = m_workspaces.back().get();
        }
        auto reusable = std::ranges::find_if(m_workspaces, [&](const auto& workspace) {
          return workspace.get() != leadingSentinel
              && workspace.get() != trailingSentinel
              && !workspace->displacedWorkspace()
              && !workspace->named()
              && !workspace->hasViews()
              && !workspace->launchReserved();
        });
        if (reusable == m_workspaces.end()) {
          // The declaration remains pending until an ordinary anonymous
          // workspace becomes empty. Sentinels are never repurposed as names.
          continue;
        }
        Workspace* workspace = reusable->get();
        ResolvedLayoutConfig layout = resolveWorkspaceLayout(config(), m_output->identity(), entry, workspace->index());
        workspace->rename(entry, workspace->index(), true);
        workspace->applyLayoutConfig(std::move(layout));
        claimed.push_back(entry);
        continue;
      }

      size_t index = 0;
      if (config().workspaces.emptyAbove
          && !m_workspaces.empty()
          && !m_workspaces.front()->named()
          && !m_workspaces.front()->hasViews()) {
        index = 1;
      }
      ResolvedLayoutConfig layout = resolveWorkspaceLayout(config(), m_output->identity(), entry, index);
      auto workspace = createConfiguredWorkspace({entry, true, std::move(layout)}, index);
      m_workspaces.insert(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index), std::move(workspace));
      claimed.push_back(entry);
    }
  }

  void WorkspaceGroup::reconcileInventory() {
    slideFinish();
    const OutputIdentity identity = m_output->identity();
    auto resolvedSet = resolveWorkspacesForOutput(config(), identity);
    m_dynamic = resolvedSet.dynamic;

    if (m_dynamic) {
      reconcileDynamic();
      kLog.info(
          "reconciled {} to {} workspaces (0 windows relocated)",
          identity.connector.empty() ? "output" : identity.connector, m_workspaces.size()
      );
      return;
    }
    m_omittedConfiguredNames = 0;

    auto& resolved = resolvedSet.workspaces;
    auto old = std::move(m_workspaces);
    std::vector<std::unique_ptr<Workspace>> temporary;
    for (auto& workspace : old) {
      if (workspace->displacedWorkspace()) {
        temporary.push_back(std::move(workspace));
      }
    }
    std::erase_if(old, [](const auto& workspace) { return workspace == nullptr; });
    std::vector<std::unique_ptr<Workspace>> next(resolved.size());

    // Preserve workspace identity by name before using position as a fallback.
    for (size_t i = 0; i < resolved.size(); ++i) {
      const auto match = std::ranges::find_if(old, [&](const auto& workspace) {
        return resolved[i].named && workspace != nullptr && workspace->named() && workspace->name() == resolved[i].name;
      });
      if (match != old.end()) {
        next[i] = std::move(*match);
      }
    }

    for (size_t i = 0; i < resolved.size(); ++i) {
      if (next[i] == nullptr && i < old.size() && old[i] != nullptr) {
        next[i] = std::move(old[i]);
      }
      if (next[i] != nullptr) {
        next[i]->rename(resolved[i].name, i, resolved[i].named);
      } else {
        next[i] = createConfiguredWorkspace(std::move(resolved[i]), i);
      }
    }

    size_t excessTemporary = 0;
    for (auto& workspace : temporary) {
      if ((workspace->hasViews() || workspace->launchReserved()) && next.size() < kMaxWorkspaces) {
        const size_t index = next.size();
        const auto& origin = workspace->displacedWorkspace();
        workspace->rename(
            origin->workspaceNamed ? origin->workspaceName : std::to_string(index + 1), index, origin->workspaceNamed
        );
        next.push_back(std::move(workspace));
      } else {
        excessTemporary += workspace->hasViews() ? 1 : 0;
        old.push_back(std::move(workspace));
      }
    }
    if (excessTemporary > 0) {
      kLog.warn(
          "{} temporary workspaces no longer fit on {}; their windows retain their disconnected homes", excessTemporary,
          identity.connector.empty() ? "output" : identity.connector
      );
    }

    const auto survives = [&](const Workspace* workspace) {
      return workspace != nullptr
          && std::ranges::any_of(next, [&](const auto& candidate) { return candidate.get() == workspace; });
    };
    const bool activeSurvives = survives(m_active);
    const bool previousSurvives = survives(m_previous);
    Workspace* replacementActive = activeSurvives ? m_active : nullptr;
    size_t relocatedViews = 0;

    m_workspaces = std::move(next);
    for (const auto& removed : old) {
      if (removed == nullptr) {
        continue;
      }
      Workspace* fallback = m_workspaces[std::min(removed->index(), resolved.size() - 1)].get();
      if (removed.get() == m_active) {
        removed->setActive(false);
        replacementActive = fallback;
      }
      // setWorkspace() erases from the source workspace's view list, so relocate from a snapshot: allViews() hands
      // back the live vector and iterating it here would invalidate the iterator on the first move.
      const std::vector<View*> relocating = removed->allViews();
      for (View* view : relocating) {
        view->setWorkspace(fallback);
        ++relocatedViews;
      }
    }

    if (!previousSurvives) {
      m_previous = nullptr;
    }
    if (!activeSurvives) {
      m_active = replacementActive;
      m_active->setActive(true);
    }
    if (m_previous == m_active) {
      m_previous = nullptr;
    }
    old.clear();
    refreshWorkspaceMetadata();
    m_model.ports.overview->onWorkspaceInventoryChanged(this);

    if (relocatedViews > 0 || !activeSurvives) {
      m_model.ports.pointer->clearConstraint();
      m_model.ports.focus->refocus();
    }
    kLog.info(
        "reconciled {} to {} workspaces ({} windows relocated)",
        identity.connector.empty() ? "output" : identity.connector, m_workspaces.size(), relocatedViews
    );
  }

  void WorkspaceGroup::refreshWorkspaceAxis() {
    const WorkspaceAxis axis = resolveWorkspaceAxis(config(), m_output->identity());
    if (axis == m_workspaceAxis) {
      return;
    }
    // Settle any live slide while the old axis still describes the offsets it installed.
    slideFinish();
    m_workspaceAxis = axis;
  }

  void WorkspaceGroup::refreshLayouts() {
    refreshWorkspaceAxis();
    for (const auto& workspace : m_workspaces) {
      // A config reload reasserts the configured mode, dropping any runtime
      // workspace-set-layout override.
      workspace->clearLayoutModeOverride();
      ResolvedLayoutConfig layout = workspaceLayout(*workspace, workspace->index());
      if (workspace->layoutConfig() != layout) {
        workspace->applyLayoutConfig(std::move(layout));
      } else {
        // Bar text such as title_format and max_tabs moves no box, so no arrange redraws the bars that show it.
        workspace->tabs().sync();
      }
    }
  }

  void WorkspaceGroup::flushArrange() {
    // Indexed, and the bound re-read every step: arrange() reaches the overview and the view animations, and a
    // workspace list that grows or shrinks under an iterator would be a use-after-free rather than a missed arrange.
    for (size_t index = 0; index < m_workspaces.size(); ++index) { // NOLINT(modernize-loop-convert)
      m_workspaces[index]->flushArrange();
    }
  }

  bool WorkspaceGroup::pruneDisplacedWorkspaces() {
    bool removed = false;
    for (size_t index = m_workspaces.size(); index-- > 0;) {
      Workspace* workspace = m_workspaces[index].get();
      if (!workspace->displacedWorkspace() || workspace->hasViews() || workspace->launchReserved()) {
        continue;
      }
      if (m_active == workspace) {
        auto replacement =
            std::ranges::find_if(m_workspaces, [](const auto& candidate) { return !candidate->displacedWorkspace(); });
        if (replacement == m_workspaces.end()) {
          replacement = std::ranges::find_if(m_workspaces, [workspace](const auto& candidate) {
            return candidate.get() != workspace && (candidate->hasViews() || candidate->launchReserved());
          });
        }
        workspace->setActive(false);
        m_active = replacement != m_workspaces.end() ? replacement->get() : nullptr;
        if (m_active != nullptr) {
          m_active->setActive(true);
        }
      }
      if (m_previous == workspace) {
        m_previous = nullptr;
      }
      m_workspaces.erase(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index));
      removed = true;
      m_model.ports.events->workspacesChanged();
    }
    return removed;
  }

  void WorkspaceGroup::reconcileDynamic() {
    if (slideActive()) {
      return;
    }

    const bool removedTemporary = pruneDisplacedWorkspaces();
    const auto finishInventoryChange = [this] {
      refreshWorkspaceMetadata();
      m_model.ports.overview->onWorkspaceInventoryChanged(this);
    };
    if (!m_dynamic) {
      if (removedTemporary) {
        finishInventoryChange();
      }
      return;
    }

    const OutputIdentity identity = m_output->identity();
    ResolvedWorkspaceSet resolved = resolveWorkspacesForOutput(config(), identity);
    // Config is committed before reload side effects run. Overview teardown can therefore reach this method while
    // m_dynamic still reflects the old inventory type; leave the transition to reconcileInventory().
    if (!resolved.dynamic) {
      if (removedTemporary) {
        finishInventoryChange();
      }
      return;
    }
    if (resolved.omittedNamed != m_omittedConfiguredNames) {
      if (resolved.omittedNamed > 0) {
        kLog.error(
            "{} named workspace declarations matching {} exceed the output limit and were omitted",
            resolved.omittedNamed, identity.connector.empty() ? "output" : identity.connector
        );
      } else if (m_omittedConfiguredNames > 0) {
        kLog.info(
            "all named workspace declarations now fit on {}", identity.connector.empty() ? "output" : identity.connector
        );
      }
      m_omittedConfiguredNames = resolved.omittedNamed;
    }
    reconcileDynamicNames(resolved.workspaces);

    // Dynamic groups keep their active empty workspace until the user leaves it. It can serve as the trailing sentinel
    // when every workspace after it is another anonymous empty, but not when a named or occupied workspace follows it.
    const bool emptyAbove = config().workspaces.emptyAbove;
    const size_t minimum = resolveDynamicWorkspaceMinimum(config(), identity);
    Workspace* frontKeeper = nullptr;
    if (emptyAbove && !m_workspaces.empty() && !m_workspaces.front()->named() && !m_workspaces.front()->hasViews()) {
      frontKeeper = m_workspaces.front().get();
    }

    // The optional leading empty and the trailing empty are distinct inventory entries, including before the first
    // view maps. A leading empty therefore cannot also serve as the trailing keeper.
    Workspace* activeKeeper = nullptr;
    if (m_active != nullptr && !m_active->named() && !m_active->hasViews()) {
      activeKeeper = m_active;
    }
    Workspace* backKeeper = nullptr;
    if (activeKeeper != nullptr && activeKeeper != frontKeeper) {
      const auto active =
          std::ranges::find_if(m_workspaces, [&](const auto& workspace) { return workspace.get() == activeKeeper; });
      const bool substantiveWorkspaceFollows = active != m_workspaces.end()
          && std::ranges::any_of(active + 1, m_workspaces.end(),
                                 [](const auto& workspace) { return workspace->named() || workspace->hasViews(); });
      if (!substantiveWorkspaceFollows) {
        backKeeper = activeKeeper;
      }
    }
    if (backKeeper == nullptr
        && !m_workspaces.empty()
        && !m_workspaces.back()->named()
        && !m_workspaces.back()->hasViews()
        && m_workspaces.back().get() != frontKeeper) {
      backKeeper = m_workspaces.back().get();
    }

    for (size_t index = m_workspaces.size(); index-- > 0;) {
      // min_workspaces is a floor on the count, not on a position. Pruning runs from the end, so it stops as soon as
      // the group would shrink past the floor and the surviving empties are the lowest-numbered ones.
      if (m_workspaces.size() <= minimum) {
        break;
      }
      Workspace* workspace = m_workspaces[index].get();
      if (!workspace->named()
          && !workspace->displacedWorkspace()
          && !workspace->hasViews()
          && !workspace->launchReserved()
          && workspace != activeKeeper
          && workspace != backKeeper
          && workspace != frontKeeper) {
        if (m_previous == workspace) {
          m_previous = nullptr;
        }
        m_workspaces.erase(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index));
        m_model.ports.events->workspacesChanged();
      }
    }
    // Filling the floor appends empty workspaces, so the last of them is the trailing empty this group needs.
    while (m_workspaces.size() < minimum) {
      backKeeper = appendDynamicWorkspace();
    }
    if ((m_workspaces.empty()
         || m_workspaces.back()->named()
         || m_workspaces.back()->hasViews()
         || m_workspaces.back().get() == frontKeeper)
        && m_workspaces.size() < kMaxWorkspaces) {
      appendDynamicWorkspace();
    }
    if (emptyAbove && frontKeeper == nullptr && m_workspaces.size() < kMaxWorkspaces) {
      prependDynamicWorkspace();
    }

    if (m_active == nullptr && !m_workspaces.empty()) {
      m_active = m_workspaces.front().get();
      m_active->setActive(true);
    }
    finishInventoryChange();
  }

  Workspace* WorkspaceGroup::workspaceAt(size_t index) const {
    if (index >= m_workspaces.size()) {
      return nullptr;
    }
    return m_workspaces[index].get();
  }

  Workspace* WorkspaceGroup::workspaceAtClamped(size_t index) const {
    Workspace* workspace = workspaceAt(index);
    if (workspace == nullptr && m_dynamic && !m_workspaces.empty()) {
      return m_workspaces.back().get();
    }
    return workspace;
  }

  Workspace* WorkspaceGroup::workspaceNamed(std::string_view name) const {
    Workspace* displaced = nullptr;
    bool ambiguous = false;
    for (const auto& entry : m_workspaces) {
      if (entry->named() && entry->name() == name) {
        if (!entry->displacedWorkspace()) {
          return entry.get();
        }
        if (displaced != nullptr) {
          ambiguous = true;
        }
        displaced = entry.get();
      }
    }
    return ambiguous ? nullptr : displaced;
  }

  Workspace* WorkspaceGroup::workspaceFromHandle(wlr_ext_workspace_handle_v1* handle) const {
    for (const auto& entry : m_workspaces) {
      if (entry->handle() == handle) {
        return entry.get();
      }
    }
    return nullptr;
  }

  WorkspaceGroup::ThawHold::ThawHold(ActivityPort* activity) : m_activity(activity) {
    m_activity->holdQosThawIntent(true);
  }

  WorkspaceGroup::ThawHold::~ThawHold() {
    if (m_activity != nullptr) {
      m_activity->holdQosThawIntent(false);
    }
  }

  void WorkspaceGroup::beginReveal(Slide& slide) {
    if (config().animation.workspaces.style != "reveal") {
      return;
    }
    auto& registry = effectRegistry();
    if (auto* shader = registry.lifecycleEffect(AnimationEvent::Workspaces)) {
      slide.reveal = fx_effect_shader_ref(shader);
      slide.row = false;
      slide.transition = beginAnimationTransition();
      if (const auto* preset = registry.animationPreset(AnimationEvent::Workspaces)) {
        slide.revealPreset = *preset;
      }
    }
  }

  Workspace* WorkspaceGroup::revealIncoming(double progress) const {
    const Slide& slide = *m_slide.data();
    Workspace* incoming = progress < 0 ? slide.previous : slide.next;
    return progress == 0 && incoming == nullptr ? slide.previous : incoming;
  }

  wlr_scene_node* WorkspaceGroup::revealRoot(bool incoming) const {
    if (!revealActive()) {
      return nullptr;
    }
    const Slide& slide = *m_slide.data();
    auto* workspace = incoming ? revealIncoming(slide.progress) : slide.base;
    return workspace != nullptr ? &workspace->tileShadowLayer()->node.parent->node : nullptr;
  }

  void WorkspaceGroup::refreshReveal() {
    if (!revealActive()) {
      return;
    }
    const auto& animation = config().animation;
    if (!animation.enabled || !animation.workspaces.enabled || animation.workspaces.style != "reveal") {
      slideFinish();
      return;
    }
    Slide& slide = *m_slide.data();
    const double progress = slide.progress;
    Workspace* incoming = revealIncoming(progress);
    const float axis = incoming != nullptr && incoming->index() < slide.base->index() ? -1.0F : 1.0F;
    for (Workspace* workspace : {slide.base, slide.previous, slide.next}) {
      if (workspace == nullptr) {
        continue;
      }
      for (auto* tree : {workspace->tileShadowLayer()->node.parent, workspace->fullscreenTree()}) {
        fx_animation_parameters parameters{};
        parameters.progress = static_cast<float>(std::clamp(std::abs(progress), 0.0, 1.0));
        parameters.linear_progress = parameters.progress;
        parameters.direction = workspace == slide.base ? -1.0F : 1.0F;
        parameters.transition_id = slide.transition.id;
        std::ranges::copy(slide.transition.seed, parameters.random_seed);
        if (slide.revealPreset) {
          auto& registry = effectRegistry();
          registry.fillTimeUniforms(parameters, registry.clockSeconds(), *slide.revealPreset, slide.reveal);
        }
        if (auto* direction = fx_parameters_add_uniform(&parameters, "andromeda_workspace_axis", FX_UNIFORM_VEC2, 1)) {
          direction->floats[0] = m_workspaceAxis == WorkspaceAxis::Horizontal ? axis : 0.0F;
          direction->floats[1] = m_workspaceAxis == WorkspaceAxis::Vertical ? axis : 0.0F;
        }
        wlr_scene_node_set_animation(&tree->node, FX_SLOT_WORKSPACES, slide.reveal, &parameters);
        if (std::ranges::find(slide.revealBound, workspace) == slide.revealBound.end()) {
          slide.revealBound.push_back(workspace);
        }
        if (!wlr_scene_node_set_animation_isolation(&tree->node, FX_SLOT_WORKSPACES, workspace)) {
          abandonReveal();
          return;
        }
      }
    }
  }

  void WorkspaceGroup::cancelReveal() {
    if (revealActive()) {
      slideFinish();
    }
  }

  void WorkspaceGroup::abandonReveal() {
    if (!revealActive()) {
      return;
    }
    Slide& slide = *m_slide.data();
    while (!slide.revealBound.empty()) {
      unbindReveal(slide, slide.revealBound.back());
    }
    fx_effect_shader_unref(slide.reveal);
    slide.reveal = nullptr;
    slide.revealPreset.reset();
    slideApply(slide.progress);
  }

  void WorkspaceGroup::unbindReveal(Slide& slide, Workspace* workspace) {
    const auto bound = std::ranges::find(slide.revealBound, workspace);
    if (bound == slide.revealBound.end()) {
      return;
    }
    slide.revealBound.erase(bound);
    wlr_scene_node_set_animation(&workspace->tileShadowLayer()->node.parent->node, FX_SLOT_WORKSPACES, nullptr, nullptr);
    wlr_scene_node_set_animation(&workspace->fullscreenTree()->node, FX_SLOT_WORKSPACES, nullptr, nullptr);
  }

  size_t WorkspaceGroup::revealBoundOutsideSlide() const {
    const Slide* slide = m_slide.data();
    if (slide == nullptr) {
      return 0;
    }
    return static_cast<size_t>(std::ranges::count_if(slide->revealBound, [this](const Workspace* workspace) {
      return !slideShows(workspace);
    }));
  }

  void WorkspaceGroup::sendSlideFrameDone(timespec* now) const {
    const Slide* slide = m_slide.data();
    if (slide == nullptr) {
      return;
    }
    for (const Workspace* workspace : slide->shown) {
      if (workspace->switchTransitionActive()) {
        workspace->sendSwitchFrameDone(now);
      }
    }
  }

  void WorkspaceGroup::slideFinish() {
    abandonReveal();
    m_slideAnim.snap(0.0);
    if (const std::optional<Slide> ended = m_slide.finish()) {
      m_slideEventPending = true;
      for (Workspace* workspace : ended->shown) {
        workspace->endSwitchTransition();
      }
    }
    if (m_active != nullptr && m_active->switchTransitionActive()) {
      m_active->endSwitchTransition();
    }
  }

  std::optional<WorkspaceGroup::SlidePick> WorkspaceGroup::pickSlide() {
    std::optional<SlidePick> pick;
    if (const Slide* slide = m_slide.data(); slide != nullptr && slide->row && m_slideAnim.animating()) {
      pick = SlidePick{.offset = slide->progress - slideLaneOf(*slide, m_active), .velocity = m_slideAnim.velocity()};
    }
    slideFinish();
    return pick;
  }

  double WorkspaceGroup::slideExtent() const {
    wlr_box box{};
    wlr_output_layout_get_box(m_model.screens.layout(), m_output->wlr(), &box);
    return m_workspaceAxis == WorkspaceAxis::Horizontal ? box.width : box.height;
  }

  Workspace* WorkspaceGroup::slideLane(const Slide& slide, int lane) const {
    if (lane == 0) {
      return slide.base;
    }
    if (!slide.row) {
      return lane == -1 ? slide.previous : lane == 1 ? slide.next : nullptr;
    }
    const auto index = static_cast<std::ptrdiff_t>(slide.base->index()) + lane;
    return index >= 0 ? workspaceAt(static_cast<size_t>(index)) : nullptr;
  }

  int WorkspaceGroup::slideLaneOf(const Slide& slide, const Workspace* workspace) {
    if (slide.row) {
      return static_cast<int>(workspace->index()) - static_cast<int>(slide.base->index());
    }
    return workspace == slide.previous ? -1 : workspace == slide.next ? 1 : 0;
  }

  double WorkspaceGroup::slideStep() const {
    // The room the bar and the dock keep free already parts two workspaces. A fullscreen window covers it.
    const bool covered = std::ranges::any_of(m_workspaces, [](const auto& workspace) {
      return std::ranges::any_of(workspace->allViews(), [](const View* view) { return view->layoutFullscreen(); });
    });
    const wlr_box usable = m_output->tilingArea();
    const double extent = slideExtent();
    const double free = m_workspaceAxis == WorkspaceAxis::Horizontal ? usable.width : usable.height;
    const double kept = covered || free <= 0 ? 0.0 : extent - free;
    return extent + std::max(0.0, static_cast<double>(Tokens::motionPageGap) - kept);
  }

  bool WorkspaceGroup::slideVisible(const Slide& slide, double away) {
    return slide.row ? std::abs(away) * slide.step < slide.extent : std::abs(away) < 1.0;
  }

  void WorkspaceGroup::slidePlace(const Slide& slide, Workspace* workspace) {
    // Increasing workspace index moves outgoing content toward negative coordinates
    // on the group's axis; the other coordinate stays at rest.
    double displacement = (slideLaneOf(slide, workspace) - slide.progress) * slide.step;
    if (slide.reveal != nullptr && (workspace == slide.base || workspace == revealIncoming(slide.progress))) {
      displacement = 0.0;
    }
    const bool horizontal = m_workspaceAxis == WorkspaceAxis::Horizontal;
    workspace->setSlideOffset(horizontal ? displacement : 0.0, horizontal ? 0.0 : displacement);
  }

  void WorkspaceGroup::slideEnter(Slide& slide, Workspace* workspace) {
    if (workspace == nullptr || std::ranges::find(slide.shown, workspace) != slide.shown.end()) {
      return;
    }
    slide.shown.push_back(workspace);
    workspace->beginSwitchTransition();
    if (workspace != m_active) {
      workspace->showSwitchViews();
      workspace->arrange(false);
    }
    slidePlace(slide, workspace);
  }

  void WorkspaceGroup::slideLeave(Slide& slide, Workspace* workspace) {
    std::erase(slide.shown, workspace);
    unbindReveal(slide, workspace);
    if (slide.previous == workspace) {
      slide.previous = nullptr;
    }
    if (slide.next == workspace) {
      slide.next = nullptr;
    }
    workspace->endSwitchTransition();
  }

  void WorkspaceGroup::slidePrune(Slide& slide, double target) {
    const double ahead = target - slide.progress;
    for (size_t i = slide.shown.size(); i-- > 0;) {
      Workspace* workspace = slide.shown[i];
      if (workspace == m_active || (!slide.row && workspace == slide.base)) {
        continue;
      }
      const double away = slideLaneOf(slide, workspace) - slide.progress;
      const bool onTheWay = away * ahead > 0.0 && std::abs(away) < std::abs(ahead);
      if (!onTheWay && !slideVisible(slide, away)) {
        slideLeave(slide, workspace);
      }
    }
  }

  bool WorkspaceGroup::slideBegin(bool includePrev, bool includeNext) {
    if (m_active == nullptr) {
      return false;
    }
    const double extent = slideExtent();
    if (extent <= 0) {
      return false;
    }
    // A slide still on screen carries on under the fingers from where it is, counted from the workspace that is now
    // active.
    double start = 0.0;
    Workspace* beside = nullptr;
    if (Slide* running = m_slide.data(); running != nullptr) {
      const int lane = slideLaneOf(*running, m_active);
      start = running->progress - lane;
      if (running->row) {
        m_slide.grab();
        running = m_slide.data();
        running->base = m_active;
        running->extent = extent;
        running->step = slideStep();
        running->progress = start;
      } else {
        beside = slideLane(*running, lane + (start < 0 ? -1 : 1));
        slideFinish();
      }
    }
    m_slideAnim.snap(0.0);
    if (!m_slide.active()) {
      const size_t idx = m_active->index();
      Slide slide;
      slide.base = m_active;
      slide.extent = extent;
      slide.step = slideStep();
      beginReveal(slide);
      if (beside == nullptr || slide.row) {
        start = 0.0;
      }
      if (!slide.row) {
        slide.previous = start < 0 ? beside : (includePrev && idx > 0) ? workspaceAt(idx - 1) : nullptr;
        slide.next = start > 0 ? beside : includeNext ? workspaceAt(idx + 1) : nullptr;
      }
      slide.progress = start;
      m_slide.track(std::move(slide), ThawHold(m_model.ports.activity));
    }
    Slide& slide = *m_slide.data();
    slideEnter(slide, slide.base);
    if (includePrev || !slide.row) {
      slideEnter(slide, slideLane(slide, -1));
    }
    if (includeNext || !slide.row) {
      slideEnter(slide, slideLane(slide, 1));
    }
    slideApply(start);
    return true;
  }

  void WorkspaceGroup::slideApply(double progress) {
    Slide& slide = *m_slide.data();
    slide.progress = progress;
    m_slideEventPending = true;
    if (slide.row) {
      const int lane = static_cast<int>(std::floor(progress));
      for (const int shown : {lane, lane + 1}) {
        if (slideVisible(slide, shown - progress)) {
          slideEnter(slide, slideLane(slide, shown));
        }
      }
      if (slideSettling()) {
        slidePrune(slide, m_slideAnim.target());
      }
    }
    for (Workspace* workspace : slide.shown) {
      slidePlace(slide, workspace);
    }
    m_output->requestFrame();
  }

  void WorkspaceGroup::slideSettle(int delta, double velocity) {
    if (m_slide.settle()) {
      slideTo(delta, velocity);
    }
  }

  void WorkspaceGroup::slideTo(int lane, double velocity) {
    Slide& slide = *m_slide.data();
    Workspace* target = slideLane(slide, lane);
    if (target == nullptr) {
      lane = 0;
      target = slide.base;
    }
    slideEnter(slide, target);
    if (target != m_active) {
      m_previous = m_active;
      m_active->setActive(false);
      m_active = target;
      m_active->setActive(true);
      if (m_previous != nullptr) {
        m_previous->showSwitchViews();
      }
    }
    // A workspace on the other side leaves the slide. One still on screen stays until it has moved off.
    slidePrune(slide, lane);
    kLog.debug("slide workspace {} → {} on {}", Private{slide.base->name()}, Private{target->name()}, m_output->wlr()->name);
    const auto& animation = config().animation;
    const auto& workspaces = animation.workspaces;
    m_slideAnim.snap(slide.progress);
    if (!animation.enabled || !workspaces.enabled) {
      m_slideAnim.snap(lane);
      slideApply(lane);
      slideFinish();
      reconcileDynamic();
      return;
    }
    m_slideEventPending = true;
    if (config().appearance.reduceMotion) {
      // Rulebook 7.8: the release settles on `close`, with no velocity carry and no overshoot.
      m_slideAnim.settleSpring(static_cast<double>(lane), motionSpring(Tokens::springClose));
    } else if (workspaces.curve.easing == Easing::Spring) {
      // A spring carries the release speed, so the slide keeps moving the way the fingers were instead of stopping
      // dead at the release and starting over from rest.
      m_slideAnim.settleSpring(static_cast<double>(lane), workspaces.curve.spring, velocity);
    } else {
      m_slideAnim.retarget(static_cast<double>(lane), workspaces.durationMs, workspaces.curve);
    }
    m_output->requestFrame();
  }

  bool WorkspaceGroup::slideRetarget(Workspace* workspace) {
    const Slide* slide = m_slide.data();
    if (slide == nullptr || (!slide->row && !slideShows(workspace))) {
      return false;
    }
    const int lane = slideLaneOf(*slide, workspace);
    const double velocity = m_slideAnim.animating() ? m_slideAnim.velocity() : 0.0;
    m_slide.settle();
    slideTo(lane, velocity);
    return true;
  }

  bool WorkspaceGroup::tickAnimations(double nowMsec) {
    const bool ticked = m_slideAnim.tick(nowMsec);
    if (ticked && m_slideAnim.animating() && m_slideAnim.curve().easing == Easing::Spring) {
      // Progress 1 is one step, so a spring that can no longer move a pixel has already landed
      // there: end it now rather than letting it creep at amplitudes the pixel grid rounds away.
      static_cast<void>(m_slideAnim.finishSpringTail(
          m_slide.data() != nullptr ? m_slide.data()->step : 0.0
      ));
    }
    if (config().animation.workspaces.style == "slide") {
      bindAnimationEffect(&m_output->viewRoot()->node, AnimationEvent::Workspaces, m_slideAnim);
    } else {
      wlr_scene_node_set_animation(&m_output->viewRoot()->node, FX_SLOT_WORKSPACES, nullptr, nullptr);
    }
    bool active = false;
    if (ticked) {
      slideApply(m_slideAnim.current());
      if (m_slideAnim.animating()) {
        active = true;
      } else {
        slideFinish();
        reconcileDynamic();
      }
    }
    // After reconcileDynamic, which may have dropped an emptied workspace.
    for (const auto& workspace : m_workspaces) {
      active = workspace->tickLayoutMotion(nowMsec) || active;
    }
    if (std::exchange(m_slideEventPending, false)) {
      m_model.ports.events->workspaceSlid(*this, nowMsec);
    }
    return active;
  }

  WorkspaceGroup::SlideReport WorkspaceGroup::slideReport() const {
    const Slide* slide = m_slide.data();
    if (slide == nullptr) {
      return {.phase = "idle", .from = m_active, .to = m_active, .progress = 0.0};
    }
    const std::string_view phase = m_slide.phase() == decltype(m_slide)::Phase::Tracking ? "tracking" : "settling";
    const int lane = slide->row ? static_cast<int>(slide->progress) : 0;
    const Workspace* from = slideLane(*slide, lane);
    const Workspace* to = slideLane(*slide, lane + (slide->progress < 0 ? -1 : 1));
    if (from == nullptr || to == nullptr) {
      const Workspace* shown = from != nullptr ? from : m_active;
      return {.phase = phase, .from = shown, .to = shown, .progress = 0.0};
    }
    return {.phase = phase, .from = from, .to = to, .progress = std::abs(slide->progress - lane)};
  }

  bool WorkspaceGroup::hasActiveAnimations() const {
    return m_slideAnim.animating()
        || std::ranges::any_of(m_workspaces, [](const auto& workspace) { return workspace->layoutMotionActive(); });
  }

  void WorkspaceGroup::activate(Workspace* workspace, bool animate) {
    if (workspace == nullptr || workspace->group() != this) {
      return;
    }
    if (m_active == workspace) {
      return;
    }
    OverviewPort& overview = *m_model.ports.overview;
    const bool overviewActive = overview.active();
    // The real trees are hidden while overview runs: the filmstrip scroll is
    // the transition, so never start a slide underneath it.
    const bool doAnimate = animate
        && config().animation.enabled
        && config().animation.workspaces.enabled
        && m_active != nullptr
        && !m_model.session.locked()
        && !overviewActive;
    // A slide still on screen turns to the new workspace with its position and speed (rulebook 7.1 r5).
    if (doAnimate && slideRetarget(workspace)) {
      return;
    }
    // A reveal that does not show the new workspace runs back through the picture it is nearest to and on to the new
    // one, so the blend on screen goes on without a step.
    Workspace* from = m_active;
    Workspace* beside = nullptr;
    double blend = 0.0;
    double blendVelocity = 0.0;
    if (const Slide* running = m_slide.data(); doAnimate && running != nullptr && running->reveal != nullptr) {
      const double side = running->progress < 0 ? -1.0 : 1.0;
      const double velocity = m_slideAnim.animating() ? m_slideAnim.velocity() * side : 0.0;
      if (Workspace* incoming = revealIncoming(running->progress); incoming != nullptr) {
        const double shown = std::clamp(std::abs(running->progress), 0.0, 1.0);
        const bool nearBase = shown < 0.5;
        from = nearBase ? running->base : incoming;
        beside = nearBase ? incoming : running->base;
        blend = nearBase ? shown : 1.0 - shown;
        blendVelocity = nearBase ? velocity : -velocity;
      }
    }
    slideFinish();
    if (!doAnimate) {
      if (m_active != nullptr) {
        m_previous = m_active;
        m_active->setActive(false);
      }
      m_active = workspace;
      m_active->setActive(true);
      kLog.debug("activate workspace {} on {}", Private{m_active->name()}, m_output->wlr()->name);
      if (overviewActive) {
        overview.onWorkspaceActivated(this);
      }
      reconcileDynamic();
      return;
    }
    const double extent = slideExtent();
    if (extent <= 0) {
      m_previous = m_active;
      m_active->setActive(false);
      m_active = workspace;
      m_active->setActive(true);
      reconcileDynamic();
      return;
    }
    Slide started;
    started.base = from;
    started.extent = extent;
    started.step = slideStep();
    beginReveal(started);
    int lane = static_cast<int>(workspace->index()) - static_cast<int>(from->index());
    if (!started.row) {
      lane = lane > 0 ? 1 : -1;
      started.previous = lane < 0 ? workspace : beside;
      started.next = lane > 0 ? workspace : beside;
      started.progress = -lane * blend;
    }
    const double velocity = started.row ? 0.0 : -lane * blendVelocity;
    const double progress = started.progress;
    m_slide.track(std::move(started), ThawHold(m_model.ports.activity));
    Slide& slide = *m_slide.data();
    slideEnter(slide, from);
    if (!slide.row) {
      slideEnter(slide, beside);
    }
    slideApply(progress);
    slideSettle(lane, velocity);
  }

  void WorkspaceGroup::select(Workspace* workspace) {
    if (workspace == nullptr || workspace->group() != this) {
      return;
    }
    Workspace* selected = workspace;
    if (m_active == workspace && config().workspaces.backAndForth && m_previous != nullptr && m_previous != m_active) {
      selected = m_previous;
    }
    activate(selected);
    m_model.ports.pointer->clearConstraint();
    m_model.ports.focus->refocus(m_output);
    m_model.ports.pointer->refocusAfterWorkspaceSwitch();
  }

  void WorkspaceGroup::deactivate(Workspace* workspace) {
    if (workspace == nullptr || m_active != workspace) {
      return;
    }
    Workspace* fallback = workspaceAt(0);
    if (fallback == workspace) {
      fallback = workspaceAt(1);
    }
    if (fallback != nullptr) {
      activate(fallback, false);
      m_model.ports.pointer->clearConstraint();
      m_model.ports.focus->refocus(m_output);
      return;
    }
    m_active->setActive(false);
    m_active = nullptr;
    m_model.ports.pointer->clearConstraint();
    m_model.ports.focus->refocus(m_output);
  }

  Workspace* WorkspaceGroup::createWorkspace(const char* /*name*/) {
    if (!m_dynamic) {
      return nullptr;
    }
    const auto empty = std::ranges::find_if(m_workspaces.rbegin(), m_workspaces.rend(), [](const auto& workspace) {
      return !workspace->displacedWorkspace() && !workspace->named() && !workspace->hasViews();
    });
    if (empty != m_workspaces.rend()) {
      kLog.debug("using empty dynamic workspace for create request on {}", m_output->wlr()->name);
      return empty->get();
    }
    return insertDynamicWorkspace(m_workspaces.size());
  }

  Workspace* WorkspaceGroup::transferDestination() {
    if (m_dynamic) {
      return createWorkspace(nullptr);
    }
    const auto empty = std::ranges::find_if(m_workspaces.rbegin(), m_workspaces.rend(), [](const auto& workspace) {
      return !workspace->displacedWorkspace() && !workspace->hasViews();
    });
    return empty != m_workspaces.rend() ? empty->get() : nullptr;
  }

  Workspace* WorkspaceGroup::displacedDestination(std::shared_ptr<const DisplacedWorkspace> origin) {
    if (origin == nullptr || m_output == nullptr || m_output->wlr() == nullptr) {
      return nullptr;
    }
    const auto existing = std::ranges::find_if(m_workspaces, [&origin](const auto& workspace) {
      const auto& saved = workspace->displacedWorkspace();
      return saved != nullptr
          && saved->outputName == origin->outputName
          && saved->workspaceName == origin->workspaceName
          && saved->workspaceIndex == origin->workspaceIndex
          && saved->workspaceNamed == origin->workspaceNamed;
    });
    if (existing != m_workspaces.end()) {
      return existing->get();
    }
    if (m_workspaces.size() >= kMaxWorkspaces) {
      return nullptr;
    }
    const size_t index = m_workspaces.size();
    auto workspace = createConfiguredWorkspace(
        {origin->workspaceNamed ? origin->workspaceName : std::to_string(index + 1), origin->workspaceNamed,
         displacedWorkspaceLayout(*origin)},
        index
    );
    workspace->m_displacedWorkspace = std::move(origin);
    if (workspace->m_displacedWorkspace->configGeneration == configStore().generation()) {
      workspace->m_layoutModeOverride = workspace->m_displacedWorkspace->layoutModeOverride;
    }
    Workspace* result = workspace.get();
    m_workspaces.push_back(std::move(workspace));
    m_model.ports.overview->onWorkspaceInventoryChanged(this);
    return result;
  }

  std::expected<Workspace*, std::string> workspaceNamed(
      const Screens& screens, std::string_view name, WorkspaceGroup* preferred, std::string_view outputName
  ) {
    const auto hasName = [name](const Workspace* workspace) { return workspace->named() && workspace->name() == name; };
    const auto groupHasName = [&hasName](const WorkspaceGroup* group) {
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (hasName(group->workspaceAt(index))) {
          return true;
        }
      }
      return false;
    };
    const auto ambiguous = [name, outputName]() -> std::expected<Workspace*, std::string> {
      const bool numeric =
          !name.empty() && std::ranges::all_of(name, [](char value) { return value >= '0' && value <= '9'; });
      const std::string token = numeric ? "\"" + std::string(name) + "\"" : std::string(name);
      return std::unexpected(
          "ambiguous workspace: "
          + std::string(name)
          + (outputName.empty() ? "" : " on output " + std::string(outputName))
          + " (qualify it as "
          + token
          + "/<output>; displaced names accept their original output)"
      );
    };
    if (!outputName.empty()) {
      if (Output* output = screens.fromName(std::string(outputName))) {
        WorkspaceGroup* group = output->workspaceGroup();
        if (group == nullptr) {
          return std::unexpected("output has no workspace group: " + std::string(outputName));
        }
        if (Workspace* workspace = group->workspaceNamed(name)) {
          return workspace;
        }
        if (groupHasName(group)) {
          return ambiguous();
        }
        return std::unexpected("unknown workspace on output " + std::string(outputName) + ": " + std::string(name));
      }

      Workspace* target = nullptr;
      for (const auto& output : screens.all()) {
        if (!output->wlr()->enabled || output->workspaceGroup() == nullptr) {
          continue;
        }
        WorkspaceGroup* group = output->workspaceGroup();
        for (size_t index = 0; index < group->workspaceCount(); ++index) {
          Workspace* workspace = group->workspaceAt(index);
          const auto& origin = workspace->displacedWorkspace();
          if (!hasName(workspace)
              || !origin
              || outputNameMatch(origin->identity(), outputName) == OutputNameMatch::None) {
            continue;
          }
          if (target != nullptr) {
            return ambiguous();
          }
          target = workspace;
        }
      }
      if (target != nullptr) {
        return target;
      }
      return std::unexpected("unknown output: " + std::string(outputName));
    }

    Workspace* target = nullptr;
    Workspace* preferredMatch = nullptr;
    bool multiple = false;
    for (const auto& output : screens.all()) {
      if (!output->wlr()->enabled || output->workspaceGroup() == nullptr) {
        continue;
      }
      WorkspaceGroup* group = output->workspaceGroup();
      Workspace* match = group->workspaceNamed(name);
      if (group == preferred) {
        preferredMatch = match;
      }
      if (match == nullptr) {
        // A group with several same-named refugees still participates in global ambiguity.
        multiple |= groupHasName(group);
        continue;
      }
      if (target != nullptr) {
        multiple = true;
      } else {
        target = match;
      }
    }
    if (multiple) {
      return preferredMatch != nullptr ? std::expected<Workspace*, std::string>(preferredMatch) : ambiguous();
    }
    if (target != nullptr) {
      return target;
    }
    return std::unexpected("unknown workspace: " + std::string(name));
  }
} // namespace andromeda
