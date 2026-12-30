#include "layer/screen_content.h"

#include "chrome/glass_panel.h"
#include "layer/layer_surface.h"
#include "model/activity_port.h"
#include "model/color_port.h"
#include "model/focus_port.h"
#include "model/layer_surfaces.h"
#include "model/model_context.h"
#include "model/overlay_port.h"
#include "output/output.h"
#include "scene/node.h"
#include "surface/client_protocols.h"
#include "view/popup.h"
#include "view/view.h"
#include "view/windows.h"
#include "wlr.h"
#include "workspace/displaced_windows.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <algorithm>

namespace andromeda {

  namespace {
    // The workspace's first mapped window in layout or client fullscreen, other than `ignored`.
    View* fullscreenViewOf(const Workspace* workspace, const View* ignored = nullptr) {
      if (workspace == nullptr) {
        return nullptr;
      }
      const auto& views = workspace->allViews();
      const auto it = std::ranges::find_if(views, [ignored](const View* view) {
        return view != ignored && view->mapped() && (view->layoutFullscreen() || view->currentFullscreen());
      });
      return it != views.end() ? *it : nullptr;
    }

    std::string_view text(const char* value) { return value != nullptr ? value : ""; }
  } // namespace

  ScreenContent::ScreenContent(const ModelContext& model, Output& output) : m_model(model), m_output(output) {}
  ScreenContent::~ScreenContent() = default;

  void ScreenContent::openWorkspaces() { m_group = std::make_unique<WorkspaceGroup>(m_model, m_output); }
  void ScreenContent::closeWorkspaces() { m_group.reset(); }
  WorkspaceGroup* ScreenContent::workspaceGroup() const { return m_group.get(); }

  const Workspace* ScreenContent::active() const { return m_group != nullptr ? m_group->active() : nullptr; }

  bool ScreenContent::hasFullscreen(const View* ignored) const {
    const ScratchpadManager* pads = m_model.windows.scratchpads();
    return fullscreenViewOf(active(), ignored) != nullptr
        || (pads != nullptr && pads->fullscreenViewOn(&m_output, ignored) != nullptr);
  }

  bool ScreenContent::hasFullscreenOnAnyWorkspace() const {
    if (m_group == nullptr) {
      return false;
    }
    for (size_t index = 0; index < m_group->workspaceCount(); ++index) {
      if (fullscreenViewOf(m_group->workspaceAt(index)) != nullptr) {
        return true;
      }
    }
    return false;
  }

  bool ScreenContent::showsFullscreen(const View* view) const {
    if (view == nullptr || !view->mapped() || !(view->layoutFullscreen() || view->currentFullscreen())) {
      return false;
    }
    const wlr_box area = m_output.layoutBox();
    const wlr_box box{view->layoutTargetX(), view->layoutTargetY(), area.width, area.height};
    wlr_box overlap{};
    return wlr_box_intersection(&overlap, &area, &box);
  }

  const View* ScreenContent::fullscreenShowing() const {
    if (const Workspace* workspace = active()) {
      const auto& views = workspace->allViews();
      const auto it = std::ranges::find_if(views, [this](const View* view) { return showsFullscreen(view); });
      if (it != views.end()) {
        return *it;
      }
    }
    const ScratchpadManager* pads = m_model.windows.scratchpads();
    return pads != nullptr ? pads->fullscreenViewOn(&m_output) : nullptr;
  }

  std::optional<FullscreenWindow> ScreenContent::activeFullscreen() const {
    View* view = fullscreenViewOf(active());
    if (view == nullptr) {
      return std::nullopt;
    }
    return FullscreenWindow{.view = view, .app = text(view->appId()), .game = view->game()};
  }

  View* ScreenContent::tearingCandidate() const {
    const Workspace* workspace = active();
    if (workspace == nullptr) {
      return nullptr;
    }
    // Cheap facts first: the walk below runs on every frame without a fullscreen focus.
    const auto eligible = [this](View* view) {
      return view != nullptr
          && view->mapped()
          && view->layoutFullscreen()
          && view->currentFullscreen()
          && view->onActiveWorkspace()
          && view->currentOutput() == &m_output
          && showsFullscreen(view);
    };
    if (View* focused = workspace->focusedView(); eligible(focused)) {
      return focused;
    }
    const auto& views = workspace->allViews();
    const auto candidate = std::ranges::find_if(views, eligible);
    return candidate != views.end() ? *candidate : nullptr;
  }

  TearingWindow ScreenContent::tearing() const {
    View* view = tearingCandidate();
    if (view == nullptr) {
      return {};
    }
    wlr_tearing_control_manager_v1* control = m_model.protocols.tearingControl;
    return {
        .view = view,
        .rule = view->resolvedRules().allowTearing,
        .asyncHint = control != nullptr
            && wlr_tearing_control_manager_v1_surface_hint_from_surface(control, view->rootSurface())
                == WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC,
    };
  }

  std::optional<FocusedWindow> ScreenContent::focused() const {
    wlr_surface* surface = m_model.ports.focus->focusedSurface();
    View* view = surface != nullptr ? View::fromSurface(surface) : nullptr;
    if (view == nullptr || !view->mapped() || view->currentOutput() != &m_output) {
      return std::nullopt;
    }
    const ResolvedWindowRule& rules = view->resolvedRules();
    return FocusedWindow{
        .hdr = rules.hdr,
        .vrr = rules.vrr,
        .hdrFullscreen = view->layoutFullscreen() || view->currentFullscreen(),
        .vrrFullscreen = view->currentFullscreen() || view->scheduledFullscreen(),
        .autoHdr = rules.hdr.has_value() && autoHdrEligible(view),
    };
  }

  bool ScreenContent::autoHdrEligible(const View* view) const {
    if (view == nullptr
        || !view->mapped()
        || !view->onActiveWorkspace()
        || view->currentOutput() != &m_output
        || (!view->layoutFullscreen() && !view->currentFullscreen())) {
      return false;
    }
    return m_model.ports.color->surfaceTreeHdrDescription(view->rootSurface()) != nullptr;
  }

  void ScreenContent::trackAutoHdr(bool on) {
    if (!on) {
      m_autoHdrOwner = nullptr;
    } else if (!autoHdrEligible(m_autoHdrOwner.get())) {
      const auto& views = m_model.windows.all();
      const auto it = std::ranges::find_if(views, [this](const auto& view) { return autoHdrEligible(view.get()); });
      m_autoHdrOwner = it != views.end() ? it->get() : nullptr;
    }
  }

  bool ScreenContent::autoHdrHeld() const { return m_autoHdrOwner != nullptr; }

  int ScreenContent::arrangeLayer(wlr_scene_tree* tree, const wlr_box* fullArea, wlr_box* usableArea, bool exclusive) {
    int keyboardZone = 0;
    // The shell bar owns the screen edge: in the exclusive pass it claims its zone before other surfaces of its
    // layer, whatever their stacking order (LayerSurfaces::raiseStatus moves it to the top of the tree).
    for (const bool status : {true, false}) {
      if (!exclusive && !status) {
        break;
      }
      wlr_scene_node* node = nullptr;
      wl_list_for_each(node, &tree->children, link) {
        SceneNode* sceneNode = sceneNodeFrom(node->data);
        if (sceneNode == nullptr || sceneNode->kind != SceneNodeKind::LayerSurface) {
          continue;
        }
        auto* layerSurface = static_cast<LayerSurface*>(sceneNode);
        if (layerSurface->scene() == nullptr) {
          continue;
        }
        wlr_layer_surface_v1* surface = layerSurface->layerSurface();
        // wlroots clears `initialized` in the unmapping commit, so an unmapped surface gets no configure.
        if (surface == nullptr || !surface->initialized || layerSurface->awaitingAccess()) {
          continue;
        }
        // Only exclusive_zone > 0 participates in the exclusive pass.
        if ((surface->current.exclusive_zone > 0) != exclusive) {
          continue;
        }
        if (exclusive && layerSurface->statusSurface() != status) {
          continue;
        }
        const wlr_box before = *usableArea;
        wlr_scene_layer_surface_v1_configure(layerSurface->scene(), fullArea, usableArea);
        // A zone at the bottom edge leaves the area's top where it was.
        if (surface->surface == m_model.ports.overlay->keyboardSurface() && usableArea->y == before.y) {
          keyboardZone += before.height - usableArea->height;
        }
      }
    }
    return keyboardZone;
  }

  void ScreenContent::layersArranged() {
    if (ScratchpadManager* scratchpad = m_model.windows.scratchpads()) {
      scratchpad->refreshOutputGeometry(&m_output);
    }
  }

  void ScreenContent::usableAreaChanged() {
    if (m_group != nullptr && m_group->active() != nullptr) {
      m_group->active()->markArrange(false);
    }
    if (ScratchpadManager* scratchpad = m_model.windows.scratchpads()) {
      scratchpad->refitMaximized();
    }
  }

  int ScreenContent::pollBackdrops() {
    int recheckMs = 0;
    const auto soonest = [&recheckMs](int ms) {
      recheckMs = ms > 0 && (recheckMs == 0 || ms < recheckMs) ? ms : recheckMs;
    };
    for (const auto& layer : m_model.layerSurfaces.all()) {
      if (layer->output() == &m_output) {
        soonest(layer->pollBackdrop());
      }
    }
    GlassPanel::pollOpening(&m_output);
    soonest(Popup::pollBackdrops(&m_output));
    for (const auto& view : m_model.windows.all()) {
      if (view->currentOutput() == &m_output) {
        soonest(view->pollBackdrop());
      }
    }
    return recheckMs;
  }

  bool ScreenContent::showsNothing() const {
    return std::ranges::none_of(m_model.layerSurfaces.all(), [](const auto& layer) { return layer->mapped(); })
        && std::ranges::none_of(m_model.windows.all(), [](const auto& view) { return view->mapped(); });
  }

  void ScreenContent::flushArrange() {
    if (m_group != nullptr) {
      m_group->flushArrange();
    }
  }

  void ScreenContent::refreshReveal() {
    if (m_group != nullptr) {
      m_group->refreshReveal();
    }
  }

  std::optional<WorkspaceReveal> ScreenContent::reveal() const {
    if (m_group == nullptr || !m_group->revealActive()) {
      return std::nullopt;
    }
    return WorkspaceReveal{.from = m_group->revealRoot(false), .to = m_group->revealRoot(true)};
  }

  void ScreenContent::abandonReveal() {
    if (m_group != nullptr) {
      m_group->abandonReveal();
    }
  }

  void ScreenContent::sendSlideFrameDone(timespec* now) const {
    if (m_group != nullptr) {
      m_group->sendSlideFrameDone(now);
    }
  }

  std::optional<LatchWindow> ScreenContent::latchWindow(wlr_surface* surface) const {
    const View* view = tearingCandidate();
    if (view == nullptr) {
      return std::nullopt;
    }
    return LatchWindow{
        .frames = view->clientFrames(surface),
        .ownsSurface = View::fromSurface(wlr_surface_get_root_surface(surface)) == view,
    };
  }

  WindowIdentity ScreenContent::identityOf(wlr_surface* surface) const {
    const View* view = View::fromSurface(wlr_surface_get_root_surface(surface));
    return view != nullptr
        ? WindowIdentity{.id = text(view->extForeignIdentifier()), .app = text(view->appId()), .title = text(view->title())}
        : WindowIdentity{};
  }

  bool ScreenContent::showsVideoOrFills(wlr_surface* surface) const {
    wlr_surface* root = wlr_surface_get_root_surface(surface);
    // A window can say it for all of its surfaces, or for the one that holds the video.
    for (wlr_surface* asked : {surface, root}) {
      const ContentType type = m_model.ports.activity->surfaceContentType(asked);
      if (type == ContentType::Video || type == ContentType::Game) {
        return true;
      }
    }
    const View* view = View::fromSurface(root);
    return view != nullptr && showsFullscreen(view);
  }

  void ScreenContent::scaleChanged() {
    m_model.windows.refreshScales();
    m_model.layerSurfaces.refreshScales();
  }
  void ScreenContent::outputReturned() { m_model.displaced.scheduleRestore(); }

} // namespace andromeda
