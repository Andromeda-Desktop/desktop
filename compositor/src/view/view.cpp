#include "view/view.h"
#include "view/snap_assist.h"

#include "config/config.h"
#include "config/resolve.h"
#include "core/animation_loop.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/effect_registry.h"
#include "scene/ssd_frame.h"
#include "scene/surface_blur.h"
#include "server/color_manager.h"
#include "server/desktop_shell.h"
#include "server/dsk_surface.h"
#include "server/server.h"
#include "server/toplevel_thumbnail.h"
extern "C" {
#include <andromedafx/render/effect.h>
}
#include "view/size_hints.h"
#include "view/view_internal.h"
// clang-format off
#include <cassert>
#include <ranges>
#include <utility>
#include <variant>
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

namespace andromeda {
  namespace {
    constexpr Logger kLog("view");

    bool sceneNodeShowsSurface(wlr_scene_node* node, wlr_surface* surface) {
      switch (node->type) {
      case WLR_SCENE_NODE_BUFFER: {
        wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
        wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
        return sceneSurface != nullptr && sceneSurface->surface == surface;
      }
      case WLR_SCENE_NODE_TREE: {
        wlr_scene_tree* tree = wlr_scene_tree_from_node(node);
        wlr_scene_node* child = nullptr;
        wl_list_for_each(child, &tree->children, link) {
          if (sceneNodeShowsSurface(child, surface)) {
            return true;
          }
        }
        return false;
      }
      default:
        return false;
      }
    }
  } // namespace

  namespace view_detail {
    void removeListener(wl_listener& listener) {
      if (listener.link.next != nullptr) {
        wl_list_remove(&listener.link);
        listener.link = {};
      }
    }

    wlr_scene_node* toplevelSurfaceTreeNode(wlr_scene_tree* xdgTree, wlr_surface* mainSurface) {
      wlr_scene_node* child = nullptr;
      wl_list_for_each(child, &xdgTree->children, link) {
        if (child->type == WLR_SCENE_NODE_TREE && sceneNodeShowsSurface(child, mainSurface)) {
          return child;
        }
      }
      return nullptr;
    }

    WorkspaceGroup* windowRuleWorkspaceGroup(Server& server, const ResolvedWindowRule& rule, WorkspaceGroup* fallback) {
      if (rule.defaultWorkspace) {
        if (const auto* name = std::get_if<WorkspaceName>(&*rule.defaultWorkspace)) {
          if (const auto target =
                  server.resolveNamedWorkspace(name->value, fallback, rule.defaultOutput.value_or(""))) {
            return (*target)->group();
          }
          if (rule.defaultOutput) {
            if (Output* output = server.outputFromName(*rule.defaultOutput); output != nullptr) {
              return output->workspaceGroup();
            }
          }
          return fallback;
        }
      }
      Output* targetOutput = nullptr;
      if (rule.defaultOutput) {
        targetOutput = server.outputFromName(*rule.defaultOutput);
      } else if (rule.defaultWorkspace) {
        const OutputRule* owner = nullptr;
        if (const auto* position = std::get_if<WorkspaceIndex>(&*rule.defaultWorkspace)) {
          owner = uniqueFixedWorkspaceOwner(config(), position->value - 1);
        }
        if (owner != nullptr) {
          targetOutput = server.outputFromName(owner->name);
        }
      }
      return targetOutput != nullptr && targetOutput->workspaceGroup() != nullptr ? targetOutput->workspaceGroup()
                                                                                  : fallback;
    }

    Workspace* windowRuleWorkspace(WorkspaceGroup* group, const ResolvedWindowRule& rule) {
      if (group == nullptr) {
        return nullptr;
      }
      Workspace* target = group->active();
      if (rule.defaultWorkspace) {
        Workspace* ruleTarget = nullptr;
        if (const auto* position = std::get_if<WorkspaceIndex>(&*rule.defaultWorkspace)) {
          ruleTarget = group->workspaceAtClamped(position->value - 1);
        } else if (const auto* name = std::get_if<WorkspaceName>(&*rule.defaultWorkspace)) {
          if (rule.defaultOutput) {
            if (const auto resolved = group->server()->resolveNamedWorkspace(name->value, group, *rule.defaultOutput);
                resolved && (*resolved)->group() == group) {
              ruleTarget = *resolved;
            }
          } else {
            ruleTarget = group->workspaceNamed(name->value);
          }
        }
        if (ruleTarget != nullptr) {
          target = ruleTarget;
        }
      }
      return target;
    }
  } // namespace view_detail

  using view_detail::removeListener;
  using view_detail::windowRuleWorkspace;
  using view_detail::windowRuleWorkspaceGroup;

  View::View(Server& server, wlr_xdg_toplevel* toplevel)
      : SceneNode(SceneNodeKind::View), m_server(&server), m_closeSnapshots(server.closeSnapshots()),
        m_toplevel(toplevel) {
    initCommon();
  }

  View::View(Server& server, wlr_xwayland_surface* xsurface)
      : SceneNode(SceneNodeKind::View), m_server(&server), m_closeSnapshots(server.closeSnapshots()),
        m_xsurface(xsurface) {
    initCommon();
  }

  void View::initCommon() {
    wlr_surface* surface = rootSurface();
    m_server->animationLoop().add(*this);
    // Register map/unmap listeners BEFORE creating the scene tree so our handlers fire before wlroots' internal unmap
    // handler disables the surface subtree (needed for close-animation buffer snapshot).
    m_map.notify = onMap;
    wl_signal_add(&surface->events.map, &m_map);
    m_unmap.notify = onUnmap;
    wl_signal_add(&surface->events.unmap, &m_unmap);
    m_rootSurfaceDestroy.notify = onRootSurfaceDestroy;
    wl_signal_add(&surface->events.destroy, &m_rootSurfaceDestroy);

    m_sceneTree = wlr_scene_tree_create(m_server->xdgTree());
    m_decoration.createShadow(m_sceneTree);
    // The content tree's direct child is the root surface's subsurface tree for both roles; the effect and clip paths
    // find the surface there.
    if (m_toplevel != nullptr) {
      m_contentTree = wlr_scene_xdg_surface_create(m_sceneTree, m_toplevel->base);
      m_toplevel->base->data = m_contentTree;
    } else {
      m_contentTree = wlr_scene_tree_create(m_sceneTree);
      wlr_scene_subsurface_tree_create(m_contentTree, surface);
      m_xsurface->data = m_contentTree;
    }
    // Both carry the tag: popups and constraints find the view through the role's `data`, layer walks through the
    // frame.
    m_sceneTree->node.data = sceneNodeData(this);
    m_contentTree->node.data = sceneNodeData(this);
    wlr_scene_node_set_enabled(&m_sceneTree->node, false);
    m_presentation.createBackdrop(m_contentTree);
    m_attachmentTree = wlr_scene_tree_create(m_sceneTree);

    // A scene-node capture uses the node's scene as its render source. Keep a
    // second scene containing only the client surfaces so transparency cannot
    // reveal the wallpaper, another window, or compositor effects.
    m_captureScene = wlr_scene_create();
    if (m_captureScene != nullptr) {
      if (ColorManager* colorManager = m_server->colorManager();
          colorManager != nullptr && !colorManager->registerScene(m_captureScene)) {
        kLog.error("failed to register window capture color resolver");
        wlr_scene_node_destroy(&m_captureScene->tree.node);
        m_captureScene = nullptr;
      }
    }
    if (m_captureScene != nullptr) {
      m_captureScene->restack_xwayland_surfaces = false;
      if (m_toplevel != nullptr) {
        wlr_scene_xdg_surface_create(&m_captureScene->tree, m_toplevel->base);
      } else {
        wlr_scene_subsurface_tree_create(&m_captureScene->tree, surface);
      }
    }
    if (m_xsurface != nullptr) {
      // Until the first configure places it, the window is drawn at the scale of the output its X position is on.
      applyXwaylandScale(m_server->xwayland()->ordinaryRegionAtX(m_xsurface->x, m_xsurface->y).scale);
    }
    notifyOutputScale();

    // The surface watcher must run before the general commit handler so a
    // newly committed content type participates in initial window rules.
    watchViewSurfaceTree(surface);
    m_commit.notify = onCommit;
    wl_signal_add(&surface->events.commit, &m_commit);

    m_requestMove.notify = onRequestMove;
    m_requestResize.notify = onRequestResize;
    m_requestMaximize.notify = onRequestMaximize;
    m_requestMinimize.notify = onRequestMinimize;
    m_requestWindowMenu.notify = onRequestWindowMenu;
    m_requestFullscreen.notify = onRequestFullscreen;
    m_setParent.notify = onSetParent;
    m_setTitle.notify = onSetTitle;
    m_setAppId.notify = onSetAppId;
    if (m_toplevel != nullptr) {
      m_destroy.notify = onDestroy;
      wl_signal_add(&m_toplevel->events.destroy, &m_destroy);
      wl_signal_add(&m_toplevel->events.request_move, &m_requestMove);
      wl_signal_add(&m_toplevel->events.request_resize, &m_requestResize);
      wl_signal_add(&m_toplevel->events.request_maximize, &m_requestMaximize);
      wl_signal_add(&m_toplevel->events.request_minimize, &m_requestMinimize);
      wl_signal_add(&m_toplevel->events.request_show_window_menu, &m_requestWindowMenu);
      wl_signal_add(&m_toplevel->events.request_fullscreen, &m_requestFullscreen);
      wl_signal_add(&m_toplevel->events.set_parent, &m_setParent);
      wl_signal_add(&m_toplevel->events.set_title, &m_setTitle);
      wl_signal_add(&m_toplevel->events.set_app_id, &m_setAppId);
      m_configure.notify = onConfigure;
      wl_signal_add(&m_toplevel->base->events.configure, &m_configure);
      m_pingTimeout.notify = onPingTimeout;
      wl_signal_add(&m_toplevel->base->events.ping_timeout, &m_pingTimeout);
      // wlroots prepares the first capabilities event before exposing the toplevel. Adjust that pending event directly,
      // because the public setter schedules a configure and the surface is not initialized until its initial commit.
      m_toplevel->scheduled.wm_capabilities &= ~WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE;
    } else {
      // The X11 window's owner tears the view down through roleDestroyed() when the surface dissociates.
      wl_signal_add(&m_xsurface->events.request_move, &m_requestMove);
      wl_signal_add(&m_xsurface->events.request_resize, &m_requestResize);
      wl_signal_add(&m_xsurface->events.request_maximize, &m_requestMaximize);
      wl_signal_add(&m_xsurface->events.request_minimize, &m_requestMinimize);
      wl_signal_add(&m_xsurface->events.request_fullscreen, &m_requestFullscreen);
      wl_signal_add(&m_xsurface->events.set_parent, &m_setParent);
      wl_signal_add(&m_xsurface->events.set_title, &m_setTitle);
      wl_signal_add(&m_xsurface->events.set_class, &m_setAppId);
      m_pingTimeout.notify = onPingTimeout;
      wl_signal_add(&m_xsurface->events.ping_timeout, &m_pingTimeout);
      m_xRequestConfigure.notify = onXwaylandRequestConfigure;
      wl_signal_add(&m_xsurface->events.request_configure, &m_xRequestConfigure);
      m_xRequestActivate.notify = onXwaylandRequestActivate;
      wl_signal_add(&m_xsurface->events.request_activate, &m_xRequestActivate);
      m_xSetHints.notify = onXwaylandSetHints;
      wl_signal_add(&m_xsurface->events.set_hints, &m_xSetHints);
      m_setDecorations.notify = onSetDecorations;
      wl_signal_add(&m_xsurface->events.set_decorations, &m_setDecorations);
      m_xShapeChanged.notify = onXwaylandShapeChanged;
      wl_signal_add(m_server->xwayland()->shapeChanged(), &m_xShapeChanged);
      syncXwaylandShape();
    }

    if (wlr_foreign_toplevel_manager_v1* manager = m_server->foreignToplevelManager()) {
      m_foreign = wlr_foreign_toplevel_handle_v1_create(manager);
      if (m_foreign != nullptr) {
        m_foreign->data = this;
        m_foreignActivate.notify = onForeignActivate;
        wl_signal_add(&m_foreign->events.request_activate, &m_foreignActivate);
        m_foreignClose.notify = onForeignClose;
        wl_signal_add(&m_foreign->events.request_close, &m_foreignClose);
        m_foreignMinimize.notify = onForeignMinimize;
        wl_signal_add(&m_foreign->events.request_minimize, &m_foreignMinimize);
        m_foreignRectangle.notify = onForeignRectangle;
        wl_signal_add(&m_foreign->events.set_rectangle, &m_foreignRectangle);
        m_foreignDestroy.notify = onForeignDestroy;
        wl_signal_add(&m_foreign->events.destroy, &m_foreignDestroy);
        updateForeignIdentity();
        updateForeignState();
      }
    }

    if (wlr_ext_foreign_toplevel_list_v1* list = m_server->extForeignToplevelList()) {
      const wlr_ext_foreign_toplevel_handle_v1_state state = {
          .title = title(),
          .app_id = appId(),
      };
      m_extForeign = wlr_ext_foreign_toplevel_handle_v1_create(list, &state);
      if (m_extForeign != nullptr) {
        m_extForeign->data = this;
        m_extForeignDestroy.notify = onExtForeignDestroy;
        wl_signal_add(&m_extForeign->events.destroy, &m_extForeignDestroy);
      }
    }
  }

  View::~View() {
    clearLaunchPlacement(true, true);
    if (m_effectSelectionIdle != nullptr) {
      wl_event_source_remove(m_effectSelectionIdle);
      m_effectSelectionIdle = nullptr;
    }
    if (m_acceptClientMaximizeIdle != nullptr) {
      wl_event_source_remove(m_acceptClientMaximizeIdle);
      m_acceptClientMaximizeIdle = nullptr;
    }
    m_server->animationLoop().remove(*this);
    m_effects.detach();
    clearViewSurfaceWatches();
    releaseDialog();
    // Teardown follows the registry's order, so either end of an attachment can go first.
    if (attached()) {
      unlinkAttachment();
    }
    for (View* attachment : m_attachments) {
      attachment->m_attachedTo = nullptr;
      wlr_scene_node_reparent(&attachment->m_sceneTree->node, m_server->xdgTree());
    }
    m_attachments.clear();
    setWorkspace(nullptr);
    // A view deleted while its role lives on (server teardown) must not leave the role pointing at freed scene nodes.
    if (m_map.link.next != nullptr) {
      if (m_toplevel != nullptr) {
        m_toplevel->base->data = nullptr;
      } else {
        m_xsurface->data = nullptr;
      }
    }
    for (wl_listener* listener :
         {&m_map, &m_unmap, &m_commit, &m_destroy, &m_requestMove, &m_requestResize, &m_requestMaximize,
          &m_requestMinimize, &m_requestWindowMenu, &m_requestFullscreen, &m_setParent, &m_setTitle, &m_setAppId, &m_configure, &m_pingTimeout, &m_xRequestConfigure,
          &m_xRequestActivate, &m_xSetHints, &m_xShapeChanged, &m_setDecorations}) {
      removeListener(*listener);
    }
    if (m_rootSurfaceDestroy.link.next != nullptr) {
      wl_list_remove(&m_rootSurfaceDestroy.link);
      m_rootSurfaceDestroy.link.next = nullptr;
      m_rootSurfaceDestroy.link.prev = nullptr;
    }
    if (m_foreign != nullptr) {
      leaveForeignOutput();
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
      m_captureSource = nullptr;
    }
    dropThumbnailSources();
    if (m_captureScene != nullptr) {
      wlr_scene_node_destroy(&m_captureScene->tree.node);
      m_captureScene = nullptr;
      m_captureBlank = nullptr;
    }
    if (m_sceneTree != nullptr) {
      // The attachment's nodes hang under the frame: release them first so their owner never destroys a freed node.
      m_chromeAttachment.reset();
      m_ssdFrame.reset();
      m_agentMark.reset();
      m_decoration.poolShadow(m_sceneTree, nullptr, 0, 0, false);
      wlr_scene_node_destroy(&m_sceneTree->node);
      m_sceneTree = nullptr;
    }
  }

  wlr_scene_tree* View::captureTree() const { return m_captureScene != nullptr ? &m_captureScene->tree : nullptr; }

  void View::refreshCaptureHidden() {
    if (m_captureScene == nullptr) {
      return;
    }
    // A window left out of captures shows nothing in its own capture, as a secure one does.
    struct Walk {
      const DskSurfaceManager* dsk;
      bool secure;
    };
    Walk walk{.dsk = m_server->dskSurfaces(), .secure = false};
    if (walk.dsk != nullptr && (walk.dsk->anySecure() || !walk.dsk->captureExcluded().empty())) {
      const auto visit = [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* data) {
        auto* walk = static_cast<Walk*>(data);
        walk->secure = walk->secure || walk->dsk->secure(surface) || walk->dsk->captureExcluded().contains(surface);
      };
      if (m_toplevel != nullptr) {
        wlr_xdg_surface_for_each_surface(m_toplevel->base, visit, &walk);
      } else if (wlr_surface* root = rootSurface()) {
        wlr_surface_for_each_surface(root, visit, &walk);
      }
    }
    if (walk.secure != m_captureBlocked) {
      m_captureBlocked = walk.secure;
      m_server->scheduleIpcWindowsEvent(false);
      m_server->scheduleSuspensionSync();
    }
    const bool hidden = walk.secure || m_server->sessionLocked();
    wlr_scene_node* child = nullptr;
    wl_list_for_each(child, &m_captureScene->tree.children, link) {
      if (m_captureBlank == nullptr || child != &m_captureBlank->node) {
        wlr_scene_node_set_enabled(child, !hidden);
      }
    }
    if (!hidden) {
      if (m_captureBlank != nullptr) {
        wlr_scene_node_set_enabled(&m_captureBlank->node, false);
      }
      return;
    }
    sizeCaptureBlank();
  }

  void View::setCaptureExcluded(bool excluded) {
    if (m_sceneTree != nullptr) {
      wlr_scene_node_set_capture_excluded(&m_sceneTree->node, excluded);
    }
    m_decoration.setShadowCaptureExcluded(excluded);
    refreshCaptureHidden();
  }

  void View::sizeCaptureBlank() {
    // A capture of an empty scene has no size, so the client gets no frame; the blank keeps a black one.
    int width = 0;
    int height = 0;
    if (m_toplevel != nullptr) {
      width = m_toplevel->base->geometry.width;
      height = m_toplevel->base->geometry.height;
    } else if (const wlr_surface* root = rootSurface()) {
      width = root->current.width;
      height = root->current.height;
    }
    static constexpr float kBlack[4] = {0.0F, 0.0F, 0.0F, 1.0F};
    if (m_captureBlank == nullptr) {
      m_captureBlank = wlr_scene_rect_create(&m_captureScene->tree, std::max(1, width), std::max(1, height), kBlack);
      if (m_captureBlank == nullptr) {
        return;
      }
    }
    wlr_scene_rect_set_size(m_captureBlank, std::max(1, width), std::max(1, height));
    wlr_scene_node_set_enabled(&m_captureBlank->node, true);
  }

  void View::moveToWorkspace(Workspace* workspace, bool attachToLayout) {
    moveToWorkspace(workspace, attachToLayout, LayoutAttachOrigin::ExistingView);
  }

  void View::moveToWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin) {
    const bool wasDisplaced = m_displacedHome.has_value();
    m_displacedHome.reset();
    setWorkspace(workspace, attachToLayout, origin);
    if (wasDisplaced) {
      m_server->scheduleDisplacedViewRestore();
    }
  }

  void View::setWorkspace(Workspace* workspace, bool attachToLayout) {
    setWorkspace(workspace, attachToLayout, LayoutAttachOrigin::ExistingView);
  }

  void View::setWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin) {
    assert(!attached());
    if (workspace != nullptr
        && m_server->scratchpadManager() != nullptr
        && m_server->scratchpadManager()->contains(this)) {
      return;
    }
    if (!m_displacedHome && !placedPinned() && workspace != nullptr && workspace->displacedWorkspace()) {
      const auto& home = workspace->displacedWorkspace();
      m_displacedHome.emplace();
      m_displacedHome->outputName = home->outputName;
      m_displacedHome->workspaceName = home->workspaceName;
      m_displacedHome->workspaceIndex = home->workspaceIndex;
      m_displacedHome->workspaceNamed = home->workspaceNamed;
      m_displacedHome->layoutModeOverride = home->layoutModeOverride;
      m_displacedHome->configGeneration = home->configGeneration;
      m_displacedHome->workspaceOrigin = home;
      m_server->scheduleDisplacedViewRestore();
    }
    if (m_workspace == workspace) {
      return;
    }
    Output* previousOutput =
        m_workspace != nullptr && m_workspace->group() != nullptr ? m_workspace->group()->output() : nullptr;
    if (m_workspace != nullptr) {
      Workspace* previous = m_workspace;
      if (Cursor* cursor = m_server->cursor();
          cursor != nullptr && cursor->isResizingView(this) && cursor->isResizingWorkspace(previous)) {
        // The resize works on the columns this window is about to leave.
        cursor->resetMode();
      }
      const bool sameGroup = workspace != nullptr && workspace->group() == previous->group();
      releaseColumnWideAloneEffect();
      m_workspace = nullptr;
      // Keep an empty destination alive until this view has been attached.
      // addView() reconciles the group after the transfer is complete.
      previous->removeView(this, !sameGroup);
    }
    m_workspace = workspace;
    if (m_workspace != nullptr) {
      m_workspace->addView(this, attachToLayout, origin);
    } else {
      // A pinned view normally hangs below an output-owned clipping root. Park its frame on the server-owned pinned
      // root before the last output is destroyed, then addView() can rehome it when an output returns. Leaving it under
      // the dying output frees nodes that the live View still owns.
      if (placedPinned()) {
        setSceneParent(m_server->pinnedTree());
      }
      setOnActiveWorkspace(true);
      refreshStateRuleEffects();
    }
    notifyOutputScale();
    if (mapped()
        && !tiled()
        && m_workspace != nullptr
        && (m_pendingFloatingWidthPx
            || m_pendingFloatingHeightPx
            || m_pendingFloatingWidth
            || m_pendingFloatingHeight
            || m_pendingFloatingPosition)) {
      auto [width, height] = floatingSize();
      const wlr_box usable = floatingUsableArea();
      const SizeHints hints = sizeHints();
      if (m_pendingFloatingWidthPx) {
        width = clampWidth(*m_pendingFloatingWidthPx, hints);
        m_pendingFloatingWidthPx.reset();
        m_pendingFloatingWidth.reset();
      } else if (m_pendingFloatingWidth && usable.width > 0) {
        width = clampWidth(floatingFractionSize(*m_pendingFloatingWidth, usable.width), hints);
        m_pendingFloatingWidth.reset();
      }
      if (m_pendingFloatingHeightPx) {
        height = clampHeight(*m_pendingFloatingHeightPx, hints);
        m_pendingFloatingHeightPx.reset();
        m_pendingFloatingHeight.reset();
      } else if (m_pendingFloatingHeight && usable.height > 0) {
        height = clampHeight(floatingFractionSize(*m_pendingFloatingHeight, usable.height), hints);
        m_pendingFloatingHeight.reset();
      }
      if (width > 0 && height > 0 && (scheduledSize().width != width || scheduledSize().height != height)) {
        requestFloatingSize(width, height);
        beginResizeAnimation(width, height);
      }
      if (m_pendingFloatingPosition) {
        if (const auto positioned = getFloatingPosition(usable, m_pendingFloatingPosition, std::array{width, height})) {
          animateTo(positioned->x, positioned->y);
          m_floating.rememberPositionFraction(*positioned, usable);
          m_pendingFloatingPosition.reset();
        }
      }
    }
    if (mapped()) {
      if (m_workspace != nullptr) {
        enterForeignOutput();
      } else {
        // An unassigned view has no output to advertise. In particular, the preferred output may be the one currently
        // being destroyed, and foreign-toplevel output membership installs a bind listener that must be gone before
        // wlr_output_finish completes.
        leaveForeignOutput();
      }
    }
    if (mapped()) {
      m_server->scheduleIpcWindowsEvent();
      syncMinimizeEligibility();
      if (previousOutput != nullptr) {
        previousOutput->updateVrr();
        previousOutput->updateHdr();
      }
      if (m_workspace != nullptr && m_workspace->group() != nullptr) {
        Output* output = m_workspace->group()->output();
        output->updateVrr();
        output->updateHdr();
      }
    }
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewWorkspaceChanged(this);
    }
  }

  bool View::attachToAvailableWorkspace(const ResolvedWindowRule& rule, LayoutAttachOrigin origin) {
    Output* requested = requestedFullscreenOutput();
    Output* preferred = requested != nullptr ? requested : m_server->outputFromWlr(m_server->preferredOutput());
    WorkspaceGroup* preferredGroup = preferred != nullptr ? preferred->workspaceGroup() : nullptr;
    WorkspaceGroup* targetGroup = windowRuleWorkspaceGroup(*m_server, rule, preferredGroup);
    Workspace* target = windowRuleWorkspace(targetGroup, rule);
    // A dialog opens with the window it belongs to, not on top of the workspace the user has gone to since.
    if (const View* parent = shellParent(); origin == LayoutAttachOrigin::OpeningView
        && parent != nullptr
        && parent->workspace() != nullptr
        && !parent->pinned()
        && !parent->onActiveWorkspace()
        && requested == nullptr
        && !rule.defaultOutput
        && !rule.defaultWorkspace) {
      target = parent->workspace();
    }
    if (target == nullptr) {
      return false;
    }
    setWorkspace(target, false, origin);
    if (m_workspace != target) {
      return false;
    }
    if (origin == LayoutAttachOrigin::OpeningView && !rule.defaultScratchpad) {
      registerOpeningAloneColumn();
    }
    target->layoutAttach(this, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx, origin);
    return true;
  }

  bool View::assignLaunchOrigin(
      std::string_view token, std::shared_ptr<WorkspaceLaunchAnchor> workspace, uint32_t timeoutMsec,
      std::string_view scratchpad
  ) {
    Workspace* target = workspace != nullptr ? workspace->workspace : nullptr;
    if (token.empty()
        || target == nullptr
        || mapped()
        || m_hasEverMapped
        || m_launchPlacementPending
        || m_launchToken.has_value()) {
      return false;
    }
    wl_event_source* timer = nullptr;
    if (timeoutMsec > 0) {
      timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_server->display()), onLaunchPlacementTimeout, this);
      if (timer == nullptr || wl_event_source_timer_update(timer, static_cast<int>(timeoutMsec)) < 0) {
        if (timer != nullptr) {
          wl_event_source_remove(timer);
        }
        return false;
      }
    }
    m_launchWorkspace = std::move(workspace);
    m_launchScratchpad = scratchpad;
    m_launchToken = token;
    m_launchWorkspaceId = target->id();
    m_launchPlacementPending = true;
    m_launchPlacementTimer = timer;
    return true;
  }

  bool View::watchVerifiedLaunchPlacement(
      FirstMapReceipt::Origin origin, const std::shared_ptr<FirstMapPlacementReply>& reply
  ) {
    if (m_toplevel == nullptr
        || mapped()
        || m_hasEverMapped
        || !m_launchPlacementPending
        || m_launchToken
        || m_launchReceipt
        || m_launchWorkspace == nullptr
        || !origin.workspace
        || origin.workspace != m_launchWorkspace->workspace
        || !m_launchScratchpad.empty()
        || m_server->sessionLocked()
        || origin.sessionTicket != m_server->sessionActivityTicket()
        || !reply
        || !reply->awaitingResult()) {
      return false;
    }
    m_launchReceipt.emplace(LaunchReceiptWatch{FirstMapReceipt(std::move(origin)), reply});
    return true;
  }

  bool View::consumeLaunchActivation(std::string_view token) {
    if (!m_launchToken || *m_launchToken != token) {
      return false;
    }
    if (m_hasEverMapped && !mapped()) {
      m_launchToken.reset();
      return false;
    }
    m_launchToken.reset();
    return true;
  }

  bool View::cancelLaunchOrigin(std::string_view token) {
    if (!m_launchToken || *m_launchToken != token) {
      return false;
    }
    clearLaunchPlacement(true, true);
    return true;
  }

  void View::clearLaunchPlacement(bool reconcile, bool clearToken) {
    Workspace* workspace = m_launchWorkspace != nullptr ? m_launchWorkspace->workspace : nullptr;
    WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
    if (m_launchPlacementTimer != nullptr) {
      wl_event_source_remove(m_launchPlacementTimer);
      m_launchPlacementTimer = nullptr;
    }
    m_launchWorkspace.reset();
    m_launchScratchpad.clear();
    m_launchPlacementPending = false;
    m_launchWorkspaceId.clear();
    if (auto watch = std::exchange(m_launchReceipt, std::nullopt)) {
      if (const auto reply = watch->reply.lock()) {
        reply->publish(false, m_server->sessionActivityTicket());
      }
    }
    if (clearToken) {
      m_launchToken.reset();
    }
    if (reconcile && group != nullptr && !m_server->stopping()) {
      group->reconcileDynamic();
    }
  }

  void View::detachWorkspace() {
    m_workspace = nullptr;
    if (!m_hasEverMapped && m_launchPlacementPending) {
      clearLaunchPlacement(true, true);
    }
    m_openingScale = 1.0;
    m_openingSlide = 0;
    m_openingFrom.reset();
    setOnActiveWorkspace(true);
  }

  void View::setOnActiveWorkspace(bool active) {
    if (placedPinned()) {
      return;
    }
    if (m_onActiveWorkspace == active) {
      return;
    }
    m_onActiveWorkspace = active;
    m_placeShows = active;
    syncShown();
    if (!mapped()) {
      return;
    }
    // The IPC window listing reports visibility.
    m_server->scheduleIpcWindowsEvent();
    if (active) {
      enterForeignOutput();
    } else {
      // Output membership tracks the physical monitor, not the active workspace: a window on another workspace is still
      // on its output. Leaving the output here would make foreign-toplevel clients drop the window from their task
      // lists. Workspace-less overlays leave here, then their owner can
      // explicitly advertise a retained output assignment.
      if (m_workspace == nullptr) {
        leaveForeignOutput();
      }
      setForeignActivated(false);
      setBorderFocused(false);
    }
    // Inside a map commit the scene has no buffer for the surface yet; the idle sync reads the settled scene.
    m_server->scheduleSuspensionSync();
    if (Output* output = currentOutput()) {
      output->updateHdr();
    }
  }

  void View::setTabHidden(bool hidden) {
    if (m_tabHidden == hidden) {
      return;
    }
    m_tabHidden = hidden;
    syncShown();
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewPresentationChanged(this);
    }
    m_server->scheduleIpcWindowsEvent();
  }

  void View::setNodeEnabled(bool placeShows) {
    m_placeShows = placeShows;
    syncShown();
  }

  bool View::transitionLifecycle(LifecycleEvent event) {
    const std::optional<Lifecycle> next = lifecycleAfter(m_lifecycle, event);
    if (!next) {
      return false;
    }
    m_lifecycle = *next;
    if (event == LifecycleEvent::Map || event == LifecycleEvent::Unmap) {
      transitionConfigure(event == LifecycleEvent::Map ? ConfigureEvent::Map : ConfigureEvent::Unmap);
    }
    syncShown();
    return true;
  }

  bool View::transitionPlacement(PlacementInput input) {
    const bool wasTiled = tiled();
    const bool applied = applyPlacementEvent(m_placement, input);
    // A layout size request belongs to the tile; a float answers its own configures.
    if (wasTiled && !tiled()) {
      m_tiledSizeRequest.reset();
    }
    return applied;
  }

  void View::syncShown() {
    if (m_sceneTree == nullptr) {
      return;
    }
    const bool shown = this->shown();
    // Every commit of a tiled view passes here: only a change reaches the inhibitor and QoS inputs.
    const bool changed = m_sceneTree->node.enabled != shown;
    wlr_scene_node_set_enabled(&m_sceneTree->node, shown);
    m_decoration.setShadowEnabled(shown);
    if (changed) {
      m_server->updateIdleInhibit();
    }
    // A peeked window that closes, minimizes or leaves the shown workspace must not leave the others faded out.
    if (changed && !shown) {
      if (DesktopShell* shell = m_server->desktopShell()) {
        shell->viewHidden(this);
      }
    }
    m_server->scheduleSuspensionSync();
  }

  void View::raiseToTop() {
    View* root = this;
    while (View* parent = root->transientParent()) {
      root = parent;
    }
    // A snap group comes up together, under the window that was raised.
    if (SnapAssist* assist = m_server->snapAssist(); assist != nullptr) {
      for (View* mate : assist->groupMates(root)) {
        mate->raiseTransientTree();
      }
    }
    root->raiseTransientTree();
    if (Workspace* home = workspace()) {
      home->raiseFloatingLayer();
    }
  }

  View* View::shellParent() const {
    wlr_surface* parentSurface = nullptr;
    if (m_toplevel != nullptr) {
      if (m_toplevel->parent != nullptr && m_toplevel->parent->base != nullptr) {
        parentSurface = m_toplevel->parent->base->surface;
      }
    } else if (m_xsurface->parent != nullptr) {
      parentSurface = m_xsurface->parent->surface;
    }
    if (parentSurface == nullptr) {
      return nullptr;
    }
    View* parent = fromSurface(parentSurface);
    if (parent == this || parent == nullptr || !parent->mapped()) {
      return nullptr;
    }
    return parent;
  }

  View* View::transientParent() const {
    if (!mapped()) {
      return nullptr;
    }
    if (m_attachedTo != nullptr) {
      return m_attachedTo;
    }
    View* parent = shellParent();
    if (parent == nullptr) {
      return nullptr;
    }
    if (m_workspace != nullptr && parent->m_workspace == m_workspace) {
      return parent;
    }
    ScratchpadManager* scratchpad = m_server->scratchpadManager();
    if (scratchpad == nullptr || !scratchpad->contains(this) || !scratchpad->contains(parent)) {
      return nullptr;
    }
    const std::string_view name = scratchpad->nameFor(this);
    return !name.empty() && scratchpad->nameFor(parent) == name ? parent : nullptr;
  }

  bool View::inheritScratchpadFromParent(bool restoreTiled) {
    ScratchpadManager* scratchpad = m_server->scratchpadManager();
    if (!mapped()
        || scratchpad == nullptr
        || scratchpad->contains(this)
        || m_initialRules.defaultScratchpad
        || m_initialRules.defaultWorkspace
        || m_initialRules.defaultPinned.value_or(false)) {
      return false;
    }
    View* parent = shellParent();
    if (parent == nullptr) {
      return false;
    }
    Workspace* restoreWorkspace = m_workspace;
    Output* restoreOutput = restoreWorkspace != nullptr && restoreWorkspace->group() != nullptr
        ? restoreWorkspace->group()->output()
        : currentOutput();
    return scratchpad->assignFromParent(
        this, parent,
        ScratchpadManager::AutomaticAdmission{
            .restoreOutput = restoreOutput,
            .restoreWorkspace = restoreWorkspace,
            .focusOrigin = scratchpad->outputFor(parent),
            .restoreTiled = restoreTiled,
            .updateRestoreLocation = true,
        }
    );
  }

  void View::syncTransientSceneParent() {
    if (!mapped() || m_workspace == nullptr || placedPinned() || m_server->cursor()->isDraggingView(this)) {
      return;
    }

    wlr_scene_tree* target = homeTree();
    if (View* parent = transientParent()) {
      wlr_scene_tree* parentTree = parent->m_sceneTree->node.parent;
      Output* output = currentOutput();
      const bool inRaisedFloatingLayer = !tiled() && !scheduledFullscreen() && m_workspace->floatingLayerRaised();
      const bool parentElevated = parentTree == m_server->dragTree()
          || (parentTree == m_workspace->fullscreenTree() && !inRaisedFloatingLayer)
          || (output != nullptr && parentTree == output->pinnedRoot());
      if (parentElevated) {
        target = parentTree;
      }
    }

    if (m_sceneTree->node.parent == target) {
      return;
    }
    setSceneParent(target);
  }

  void View::raiseTransientTree() {
    // An attached dialog stacks inside its parent's frame, which its parent's own raise already carried.
    if (attached()) {
      return;
    }
    syncTransientSceneParent();
    wlr_scene_node_raise_to_top(&m_sceneTree->node);

    const auto views = m_server->registry().all();
    for (const auto& view : std::views::reverse(views)) {
      View* child = view.get();
      if (child != nullptr && child != this && child->transientParent() == this) {
        child->raiseTransientTree();
      }
    }
  }

  void View::setInScratchpad(bool scratchpad) {
    if (m_inScratchpad == scratchpad) {
      return;
    }
    m_inScratchpad = scratchpad;
    setBorderFocused(m_borderFocusedState);
    refreshStateRuleEffects();
  }

  void View::setSceneParent(wlr_scene_tree* parent) {
    wlr_scene_node_reparent(&m_sceneTree->node, parent);
    syncShadowPool();
    // Another parent can put the window elsewhere in layout coordinates.
    if (m_xsurface != nullptr && mapped()) {
      syncXwaylandConfigure();
    }
  }

  void View::syncShadowPool() {
    wlr_scene_tree* pool = m_workspace != nullptr && m_sceneTree->node.parent == m_workspace->viewLayer(true)
        ? m_workspace->tileShadowLayer()
        : nullptr;
    m_decoration.poolShadow(m_sceneTree, pool, layoutX(), layoutY() - lift(), m_sceneTree->node.enabled);
  }

  void View::setScenePosition(int x, int y) {
    // An attached dialog's frame offset belongs to its parent's layoutAttachments().
    if (attached()) {
      return;
    }
    wlr_scene_node_set_position(&m_sceneTree->node, x, y - m_liftShift);
    m_decoration.setShadowPosition(x, y - m_liftShift);
    if (m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
  }

  int View::layoutX() const {
    return m_attachedTo != nullptr ? m_attachedTo->layoutX() + m_sceneTree->node.x : m_sceneTree->node.x;
  }

  int View::layoutY() const {
    return m_attachedTo != nullptr ? m_attachedTo->layoutY() + m_sceneTree->node.y
                                   : m_sceneTree->node.y + m_liftShift;
  }

  int View::layoutTargetX() const {
    return m_attachedTo != nullptr ? m_attachedTo->layoutTargetX() + m_sceneTree->node.x
                                   : static_cast<int>(std::lround(m_posX.target()));
  }

  int View::layoutTargetY() const {
    return m_attachedTo != nullptr ? m_attachedTo->layoutTargetY() + m_sceneTree->node.y
                                   : static_cast<int>(std::lround(m_posY.target()));
  }

  void View::applySeatFocus(bool withKeyboard, bool raise) {
    // Mechanism only. Policy lives in Server::focusView; do not call directly
    // from input/event code.
    if ((!m_onActiveWorkspace && !placedPinned()) || !acceptsKeyboardFocus()) {
      return;
    }

    wlr_seat* seat = m_server->seat()->wlr();
    wlr_surface* surface = rootSurface();
    // Always clear other views first: the previous seat surface may be a layer, so
    // deactivating only that surface can leave another window's focus border on.
    m_server->deactivateViews(this);
    static std::uint64_t lastFocusSerial = 0;
    m_focusSerial = ++lastFocusSerial;

    if (raise) {
      raiseToTop();
    }
    if (!scheduledActivated()) {
      setActivatedState(true);
    } else {
      reclaimXwaylandFocus();
    }
    setBorderFocused(true);
    setForeignActivated(true);

    if (!withKeyboard) {
      return;
    }

    // Re-focusing the popup's owning toplevel must preserve its active XDG
    // keyboard grab. Ending that grab tells wlroots to dismiss the popup.
    if (seat->keyboard_state.focused_surface == surface) {
      return;
    }

    // A popup can still own wlroots' keyboard grab when its dismissing click
    // reaches another view. Let that click transfer the seat immediately
    // instead of losing the enter to a popup that is about to disappear. A
    // data-device drag is different: it deliberately owns the grab until the
    // initiating button is released, and FocusManager replays the selected
    // view when that happens.
    if (seat->drag == nullptr && wlr_seat_keyboard_has_grab(seat)) {
      wlr_seat_keyboard_end_grab(seat);
    }
    m_server->notifyKeyboardEnter(surface);
  }

  void View::scheduleFrame() {
    if (Output* output = currentOutput()) {
      output->requestFrame();
    }
  }

  bool View::layoutFullscreen() const { return scheduledFullscreen(); }

  pid_t View::pid() const {
    if (m_xsurface != nullptr) {
      return m_xsurface->pid > 0 ? m_xsurface->pid : -1;
    }
    return surfaceClientPid(rootSurface());
  }

  int View::onLaunchPlacementTimeout(void* data) {
    auto* self = static_cast<View*>(data);
    self->clearLaunchPlacement(true, true);
    return 0;
  }

  void View::onSetTitle(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_setTitle);
    self->handleSetTitle();
  }

  // A suspended view gets frame callbacks only while it owes a configure, so a sent configure arms the tick.
  void View::onConfigure(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_configure);
    self->transitionConfigure(ConfigureEvent::Sent);
    if (self->suspended()) {
      self->m_server->armBackgroundFrameTimer();
    }
  }

  void View::onPingTimeout(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_pingTimeout);
    self->setNotResponding(true);
  }

  void View::onSetAppId(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_setAppId);
    self->handleSetAppId();
  }

  wlr_box View::targetBox() const {
    // A window that mapped in this same dispatch has its arrange still pending, so its slot is missing or stale.
    const bool inLayout = m_workspace != nullptr && m_workspace->layout().columnOf(this) >= 0;
    if (inLayout) {
      m_workspace->flushArrange();
    }
    if (scheduledFullscreen()) {
      // Fullscreen takes the output's size; the strip still places a tiled one at its column.
      const wlr_box area = fullscreenArea();
      return {layoutTargetX(), layoutTargetY(), area.width, area.height};
    }
    if (inLayout) {
      return m_workspace->presentedTiledBox(this);
    }
    // A float's scheduled size is the one a maximize or resize is taking it to, and the client's own once it settled.
    const wlr_box& geometry = committedContentBox();
    const int width = scheduledSize().width > 0 ? scheduledSize().width : geometry.width;
    const int height = scheduledSize().height > 0 ? scheduledSize().height : geometry.height;
    return {layoutTargetX(), layoutTargetY(), width, height};
  }

  Output* View::currentOutput() const {
    if (m_attachedTo != nullptr) {
      return m_attachedTo->currentOutput();
    }
    if (m_workspace != nullptr && m_workspace->group() != nullptr && m_workspace->group()->output() != nullptr) {
      return m_workspace->group()->output();
    }
    if (m_server != nullptr && m_server->scratchpadManager() != nullptr) {
      if (Output* output = m_server->scratchpadManager()->outputFor(this)) {
        return output;
      }
    }
    // Other floating views with no workspace use their scene coordinates.
    if (m_sceneTree != nullptr && m_server != nullptr && m_server->outputLayout() != nullptr) {
      if (Output* output =
              m_server->outputAt(layoutX() + (currentSize().width / 2), layoutY() + (currentSize().height / 2))) {
        return output;
      }
    }
    return m_server->outputFromWlr(m_server->preferredOutput());
  }

  void View::notifyOutputScale() {
    Output* output = currentOutput();
    if (output == nullptr || rootSurface() == nullptr) {
      return;
    }
    if (m_captureSource != nullptr) {
      andromedafx_scene_capture_source_set_scale(m_captureSource, output->wlr()->scale);
    }
    for (ToplevelThumbnailSource* thumbnail : m_thumbnailSources) {
      andromedafx_scene_capture_source_set_scale(thumbnail->source, output->wlr()->scale);
    }
    forEachSurface(&Output::notifySurfaceScaleIter, output);
    forEachPopupSurface(&Output::notifySurfaceScaleIter, output);
    // Chrome that renders text follows the scale too.
    layoutChromeAttachment(m_chromeContentWidth, m_chromeContentHeight);
  }

  void View::unconstrainPopup(wlr_xdg_popup* popup) {
    if (popup == nullptr || m_sceneTree == nullptr || m_toplevel == nullptr) {
      return;
    }
    Output* output = currentOutput();
    if (output == nullptr) {
      return;
    }

    wlr_box target = scheduledFullscreen() ? fullscreenArea() : output->usableArea();
    if (target.width <= 0 || target.height <= 0) {
      wlr_output_layout_get_box(m_server->outputLayout(), output->wlr(), &target);
    }
    if (target.width <= 0 || target.height <= 0) {
      return;
    }

    int lx = 0;
    int ly = 0;
    if (!wlr_scene_node_coords(&m_sceneTree->node, &lx, &ly)) {
      return;
    }

    // wlroots supports flip, slide, and resize adjustments from the client's xdg-positioner. For tiled views, constrain
    // horizontally to the window geometry, so a nested menu at the right edge flips or slides left even when the tile
    // itself is flush with the output edge. Vertically, use the output working area. Floating popups can use the whole
    // area. The box is in root toplevel surface coordinates. The xdg scene root is positioned at the window geometry,
    // not at the surface origin.
    const wlr_box& geometry = committedContentBox();
    const wlr_box box{
        .x = tiled() ? geometry.x : target.x - lx + geometry.x,
        .y = target.y - ly + geometry.y,
        .width = tiled() ? geometry.width : target.width,
        .height = target.height,
    };
    wlr_xdg_popup_unconstrain_from_box(popup, &box);
  }

  View* View::fromSurface(wlr_surface* surface) {
    // Both roles point their `data` at the view's content tree, which carries the view's tag.
    const auto viewFromContentTree = [](void* data) -> View* {
      auto* tree = static_cast<wlr_scene_tree*>(data);
      if (tree == nullptr) {
        return nullptr;
      }
      SceneNode* node = sceneNodeFrom(tree->node.data);
      if (node == nullptr || node->kind != SceneNodeKind::View) {
        return nullptr;
      }
      return static_cast<View*>(node);
    };
    wlr_surface* walk = surface;
    while (walk != nullptr) {
      walk = wlr_surface_get_root_surface(walk);
      if (wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_try_from_wlr_surface(walk)) {
        return viewFromContentTree(toplevel->base->data);
      }
      // Override-redirect X11 windows carry no content tree and resolve to no view.
      if (wlr_xwayland_surface* xsurface = wlr_xwayland_surface_try_from_wlr_surface(walk)) {
        return viewFromContentTree(xsurface->data);
      }
      if (wlr_xdg_popup* popup = wlr_xdg_popup_try_from_wlr_surface(walk)) {
        walk = popup->parent;
        continue;
      }
      break;
    }
    return nullptr;
  }

  wlr_scene_tree* View::homeTree() const {
    if (m_attachedTo != nullptr) {
      return m_attachedTo->m_attachmentTree;
    }
    const bool fs = scheduledFullscreen();
    if (m_workspace != nullptr) {
      return fs || m_workspace->liftedAboveFullscreen(this) ? m_workspace->fullscreenTree()
                                                            : m_workspace->viewLayer(tiled());
    }
    if (m_inScratchpad) {
      return fs ? m_server->fullscreenTree() : m_server->scratchpadManager()->treeFor(this);
    }
    return fs ? m_server->fullscreenTree() : m_server->xdgTree();
  }

  void View::deferActivation(bool trusted, ActivationContext origin) {
    // A current trusted request beats a current untrusted one; a current
    // request always beats one retired by the session lock.
    m_deferredActivation.offer(origin, m_server->activationContext(), trusted);
  }

  void View::deferBackgroundActivation() { m_deferredActivation.offerBackground(m_server->activationContext()); }

  void View::setXdgTag(std::string_view tag) {
    if (m_xdgTag == tag) {
      return;
    }
    m_xdgTag = std::string(tag);
    m_server->scheduleIpcWindowsEvent();
    if (mapped()) {
      applyDynamicRules();
    }
  }

  void View::setIconName(std::string_view name) {
    if (m_iconName == name) {
      return;
    }
    m_iconName = std::string(name);
    m_server->scheduleIpcWindowsEvent();
  }
} // namespace andromeda
