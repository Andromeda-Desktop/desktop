#include "view/popup.h"

#include "core/animation_loop.h"
#include "dsk-surface-v1-protocol.h"
#include "model/activity_port.h"
#include "model/layer_host.h"
#include "model/model_context.h"
#include "output/output.h"
#include "scene/node.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <string_view>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {
    std::vector<Popup*>& livePopups() {
      static std::vector<Popup*> popups;
      return popups;
    }

    // The desktop's own toolkit binds dsk_surface_manager_v1 and draws the way in and out of its popups itself.
    bool bindsDskSurfaces(wl_client* client) {
      bool binds = false;
      wl_client_for_each_resource(
          client,
          [](wl_resource* resource, void* data) {
            const bool found = std::string_view(wl_resource_get_class(resource)) == dsk_surface_manager_v1_interface.name;
            *static_cast<bool*>(data) = found;
            return found ? WL_ITERATOR_STOP : WL_ITERATOR_CONTINUE;
          },
          &binds
      );
      return binds;
    }
  } // namespace

  void Popup::applyGlassToAll() {
    for (Popup* popup : livePopups()) {
      if (popup->glassState() == nullptr) {
        popup->m_blur.setMaterial(popup->glassMaterial());
      } else if (popup->m_popup->base->surface->mapped) {
        popup->updateGlass();
      }
    }
  }

  int Popup::pollBackdrops(const Output* output) {
    int recheckMs = 0;
    for (Popup* popup : livePopups()) {
      if ((popup->glassState() != nullptr || popup->m_look.running()) && popup->parentOutput() == output) {
        const int ms = popup->pollBackdrop();
        recheckMs = ms > 0 && (recheckMs == 0 || ms < recheckMs) ? ms : recheckMs;
      }
    }
    return recheckMs;
  }

  Output* Popup::parentOutput() const {
    if (const LayerHost* layer = LayerHost::fromSurface(m_popup->parent)) {
      return layer->output();
    }
    const View* view = View::fromSurface(m_popup->parent);
    return view != nullptr ? view->currentOutput() : nullptr;
  }

  const DskSurfaceManager::State* Popup::glassState() const {
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_popup->base->surface) : nullptr;
    return state != nullptr && !state->shapes.empty() ? state : nullptr;
  }

  void Popup::syncInks() {
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_popup->base->surface) : nullptr;
    if (state == nullptr) {
      return;
    }
    const wlr_box& geometry = m_popup->base->geometry;
    const RolePieces read = readRolePieces(state, geometry, m_announced);
    m_inks.sync(read.pieces, configInkRules());
    if (read.goesOnOver) {
      m_inks.choose(*read.goesOnOver);
    }
    if (m_inks.choosing() && m_tree != nullptr) {
      const auto parent = std::ranges::find_if(livePopups(), [this](const Popup* other) {
        return other->m_popup->base->surface == m_popup->parent;
      });
      const LayerHost* layer = LayerHost::fromSurface(m_popup->parent);
      const RoleInks* from = parent != livePopups().end() ? &(*parent)->m_inks : layer != nullptr ? &layer->inks() : nullptr;
      if (from == nullptr || !m_inks.adopt(*from)) {
        // The scene node takes the place the popup is configured with only once the client acks it.
        wlr_scene_tree* tree = m_tree->node.parent;
        const wlr_box& at = m_popup->scheduled.geometry;
        wlr_box behind = read.opening;
        int x = 0;
        int y = 0;
        wlr_scene_node_coords(&tree->node, &x, &y);
        behind.x += x + at.x - geometry.x;
        behind.y += y + at.y - geometry.y;
        m_look.start(parentOutput(), behind);
      }
    }
    sendInks();
  }

  void Popup::sendInks() {
    if (DskSurfaceManager::State* state = m_model.protocols.dskSurfaces->state(m_popup->base->surface)) {
      state->openedOver = m_inks.openedOver();
    }
    for (const RoleInks::Change& change : m_inks.takeChanges()) {
      m_model.protocols.dskSurfaces->sendInk(m_popup->base->surface, change.identity, change.ink, change.animate);
    }
    if (Output* out = m_inks.animating() ? parentOutput() : nullptr) {
      out->requestFrame();
    }
  }

  bool Popup::updateShapeGlass(const SurfaceBlurOptions& options) {
    const DskSurfaceManager::State* state = glassState();
    if (state == nullptr) {
      m_shadow.hide();
      return false;
    }
    const DskSurfaceManager::ShapeMotion& shape = *state->shapes.front();
    const wlr_box& geometry = m_popup->base->geometry;
    wlr_scene_tree* tree = m_tree;
    m_glass = drawDskShape(
        m_blur, *state, shape, tree, m_popup->base->surface, wlr_box{0, 0, geometry.width, geometry.height}, geometry,
        options, 1.0F, &m_inks, ShapeMeasures::Density
    );
    if (castsShadow(shape)) {
      const auto opacity = std::clamp(shape.value(SurfaceMotion::Property::Opacity)[0], 0.0, 1.0);
      drawDskShapeShadow(
          m_shadow, shape, tree, -geometry.x, -geometry.y, 1.0, static_cast<float>(opacity), kUnmeasuredBackdrop
      );
    } else {
      m_shadow.hide();
    }
    densityChanged(m_density.retint(m_glass));
    return true;
  }

  int Popup::pollBackdrop() {
    if (const auto bright = m_look.poll(parentOutput())) {
      m_inks.choose(*bright);
      sendInks();
      if (m_popup->base->surface->mapped) {
        updateGlass();
      }
    }
    fx_backdrop_luminance sample{};
    if (m_blur.pollBackdrop(&sample)) {
      densityChanged(m_density.sample(m_glass, sample.lower, sample.upper));
    }
    return m_blur.backdropPollMs();
  }

  void Popup::densityChanged(bool glides) {
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    if (dsk != nullptr && m_density.measured()) {
      dsk->sendDensity(m_popup->base->surface, m_density.target());
    }
    if (Output* out = parentOutput(); glides && out != nullptr) {
      out->requestFrame();
    }
    const auto& tint = m_glass.tint;
    m_blur.setTintMix({tint[0], tint[1], tint[2]}, m_density.amount(tint[3], m_glass.dense));
  }

  bool Popup::tickAnimations(double nowMsec) {
    // dsk_shape_v1 animations (an opacity fade the client hands over) move the glass between commits.
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    const bool moved = dsk != nullptr && glassState() != nullptr
        && dsk->tick(m_popup->base->surface, nowMsec);
    if (m_inks.tick(nowMsec) || moved) {
      updateGlass();
    }
    if (m_density.tick(nowMsec)) {
      densityChanged(false);
    }
    if (m_motion.tick(nowMsec)) {
      m_motion.apply(place());
      updateGlass();
    }
    return hasActiveAnimations();
  }

  bool Popup::hasActiveAnimations() const {
    if (m_density.animating() || m_inks.animating() || m_motion.animating()) {
      return true;
    }
    const DskSurfaceManager::State* state = glassState();
    if (state == nullptr) {
      return false;
    }
    // Loops never settle: they get frames only while the popup shows (dsk_shape_v1.loop).
    const bool shows = m_popup->base->surface->mapped;
    return std::ranges::any_of(state->shapes, [shows](const SurfaceMotion* shape) {
      return shape->settling() || (shows && shape->looping());
    });
  }

  wlr_scene_tree* Popup::treeOf(const wlr_surface* surface) {
    const auto popup = std::ranges::find_if(livePopups(), [surface](const Popup* other) {
      return other->m_popup->base->surface == surface;
    });
    return popup != livePopups().end() ? (*popup)->m_tree.get() : nullptr;
  }

  wlr_scene_tree* Popup::parentTree(const wlr_xdg_popup* popup) {
    // A client may keep the xdg_surface of a popup that is gone, or that was never placed, and name it as a parent.
    const wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_try_from_wlr_surface(popup->parent);
    return toplevel != nullptr ? static_cast<wlr_scene_tree*>(toplevel->base->data) : treeOf(popup->parent);
  }

  Popup::Popup(const ModelContext& model, wlr_xdg_popup* popup, wlr_scene_tree* parentTree, wlr_scene_tree* captureTree)
      : m_model(model), m_popup(popup) {
    if (parentTree == nullptr) {
      parentTree = Popup::parentTree(m_popup);
      assert(parentTree != nullptr);
    }
    const auto parent = std::ranges::find_if(livePopups(), [this](const Popup* other) {
      return other->m_popup->base->surface == m_popup->parent;
    });
    m_host = parent != livePopups().end() ? (*parent)->m_host.get() : parentTree;
    wlr_scene_tree* tree = wlr_scene_xdg_surface_create(parentTree, m_popup->base);
    m_tree = tree;
    if (tree != nullptr) {
      // wlr_scene_xdg_surface_create makes the surface tree the first child.
      m_surfaces = wlr_scene_tree_from_node(wl_container_of(tree->children.next, &m_surfaces->node, link));
    }
    if (const View* view = View::fromSurface(m_popup->base->surface); view != nullptr && view->agentMark() != nullptr) {
      view->agentMark()->raisePointer();
    }
    m_ownClient = bindsDskSurfaces(wl_resource_get_client(m_popup->resource));
    if (captureTree != nullptr) {
      wlr_scene_xdg_surface_create(captureTree, m_popup->base);
    }

    m_commit.notify = onCommit;
    wl_signal_add(&m_popup->base->surface->events.commit, &m_commit);
    m_reposition.notify = onReposition;
    wl_signal_add(&m_popup->events.reposition, &m_reposition);
    m_configure.notify = onConfigure;
    wl_signal_add(&m_popup->base->events.configure, &m_configure);
    m_map.notify = onMap;
    wl_signal_add(&m_popup->base->surface->events.map, &m_map);
    m_unmap.notify = onUnmap;
    wl_signal_add(&m_popup->base->surface->events.unmap, &m_unmap);
    m_destroy.notify = onDestroy;
    wl_signal_add(&m_popup->events.destroy, &m_destroy);
    livePopups().push_back(this);
    m_model.animation.add(*this);
  }

  Popup::~Popup() {
    m_model.animation.remove(*this);
    std::erase(livePopups(), this);
    if (m_commit.link.next != nullptr) {
      wl_list_remove(&m_commit.link);
      wl_list_remove(&m_reposition.link);
      wl_list_remove(&m_configure.link);
      wl_list_remove(&m_map.link);
      wl_list_remove(&m_unmap.link);
      wl_list_remove(&m_destroy.link);
    }
  }

  void Popup::onCommit(wl_listener* listener, void* /*data*/) {
    Popup* self = wl_container_of(listener, self, m_commit); // NOLINT(modernize-use-auto)
    self->handleCommit();
  }

  void Popup::onReposition(wl_listener* listener, void* /*data*/) {
    Popup* self = wl_container_of(listener, self, m_reposition); // NOLINT(modernize-use-auto)
    self->handleReposition();
  }

  void Popup::onConfigure(wl_listener* listener, void* /*data*/) {
    Popup* self = wl_container_of(listener, self, m_configure); // NOLINT(modernize-use-auto)
    self->handleConfigure();
  }

  void Popup::onMap(wl_listener* listener, void* /*data*/) {
    Popup* self = wl_container_of(listener, self, m_map); // NOLINT(modernize-use-auto)
    if (View* view = View::fromSurface(self->m_popup->parent)) {
      view->watchPopupSurfaceTree(self->m_popup->base->surface);
    }
    self->refreshWindowCapture();
    self->handleMap();
  }

  void Popup::onUnmap(wl_listener* listener, void* /*data*/) {
    Popup* self = wl_container_of(listener, self, m_unmap); // NOLINT(modernize-use-auto)
    self->handleUnmap();
  }

  void Popup::handleUnmap() {
    m_mapping = false;
    if (!m_ownClient) {
      const PopupGlass glass = popupGlass();
      m_motion.close(
          m_model.popupReturns, m_model.animation, m_model.protocols.dskSurfaces.get(), parentOutput(), place(),
          m_blur.active() ? &glass : nullptr
      );
    }
    m_blur.hide();
    m_density.reset();
    m_inks.reset();
    m_look.reset();
    m_announced.reset();
    m_repositions.clear();
    refreshWindowCapture();
  }

  // The window capture tree holds every popup of the window: a new one shows in it unless this hides it again.
  void Popup::refreshWindowCapture() const {
    if (View* view = View::fromSurface(m_popup->parent)) {
      view->refreshCaptureHidden();
    }
  }

  void Popup::onDestroy(wl_listener* listener, void* /*data*/) {
    Popup* self = wl_container_of(listener, self, m_destroy); // NOLINT(modernize-use-auto)
    self->handleDestroy();
  }

  glass::Material Popup::glassMaterial() const {
    // A shell popover takes the island glass.
    glass::Material material =
        configGlass(LayerHost::fromSurface(m_popup->parent) != nullptr ? glass::Kind::Shape : glass::Kind::Menu);
    // Without a dsk shape the card edge is unknown: a rim or lens would trace the square buffer box.
    material.rim = 0.0F;
    material.lens = 0.0F;
    return material;
  }

  PopupPlace Popup::place() const {
    const wlr_box& geometry = m_popup->base->geometry;
    const wlr_box& at = m_popup->current.geometry;
    // Both in the parent's window geometry.
    const wlr_box& anchor = m_popup->scheduled.rules.anchor_rect;
    return {
        .host = m_host,
        .surfaces = m_surfaces,
        .width = geometry.width,
        .height = geometry.height,
        .surfaceX = -geometry.x,
        .surfaceY = -geometry.y,
        .anchorX = anchor.x + anchor.width / 2.0 - at.x,
        .anchorY = anchor.y + anchor.height / 2.0 - at.y,
    };
  }

  void Popup::handleCommit() {
    if (std::exchange(m_mapping, false)) {
      // A popup without a grab is a tooltip or a completion list: it comes and goes under the user's hands.
      m_motion.open(m_model.popupReturns, place(), m_popup->seat == nullptr);
    } else if (m_motion.animating()) {
      m_motion.apply(place());
    }
    updateGlass();
    // A shape animation applied on this commit runs in the frame loop.
    if (Output* out = hasActiveAnimations() ? parentOutput() : nullptr) {
      out->requestFrame();
    }
    if (!m_popup->base->initial_commit) {
      return;
    }

    // New popups miss the parent's map/workspace-time scale notify; tell them the parent's output scale before the
    // first configure so scale-aware clients size and map input correctly from frame one.
    if (Output* output = parentOutput()) {
      wlr_xdg_surface_for_each_surface(m_popup->base, &Output::notifySurfaceScaleIter, output);
    }

    unconstrain();
    syncInks();
  }

  PopupGlass Popup::popupGlass() const {
    PopupGlass glass{.options = {}, .material = glassMaterial(), .region = std::nullopt};
    const pixman_region32_t* region = nullptr;
    wlr_surface* surface = m_popup->base->surface;
    if (LayerHost* layer = LayerHost::fromSurface(m_popup->parent)) {
      glass.options = layer->popupBlurOptions();
      region = layer->clientBlurRegion(surface);
    } else if (View* view = View::fromSurface(m_popup->parent)) {
      glass.options = view->popupBlurOptions();
      region = view->clientBlurRegion(surface);
    }
    // A popup lies over its parent's content, never on the bare wallpaper the optimized blur caches.
    glass.options.optimized = false;
    // A client blur region turns popup blur on, as it does for windows; it is the exact shape, so no alpha test.
    if (region != nullptr && pixman_region32_not_empty(region)) {
      glass.options.enabled = true;
      glass.options.ignoreAlpha = 0.0F;
      const wlr_box& geometry = m_popup->base->geometry;
      int count = 0;
      const pixman_box32_t* boxes = pixman_region32_rectangles(region, &count);
      glass.region.emplace(boxes, boxes + count);
      for (pixman_box32_t& box : *glass.region) {
        box.x1 -= geometry.x;
        box.x2 -= geometry.x;
        box.y1 -= geometry.y;
        box.y2 -= geometry.y;
      }
    }
    return glass;
  }

  void Popup::updateGlass() {
    if (m_tree == nullptr) {
      return;
    }
    // The first commit has no place yet: handleCommit reads its glass once it is unconstrained.
    if (!m_popup->base->initial_commit) {
      syncInks();
    }
    const PopupGlass glass = popupGlass();
    if (!updateShapeGlass(glass.options)) {
      drawPopupGlass(
          m_blur, glass, m_motion.motion(), m_tree, m_popup->base->surface, m_popup->base->geometry
      );
    }
  }

  void Popup::unconstrain() {
    if (LayerHost* layer = LayerHost::fromSurface(m_popup->parent)) {
      layer->unconstrainPopup(m_popup);
    } else if (View* view = View::fromSurface(m_popup->parent)) {
      view->unconstrainPopup(m_popup);
    }
    // Unconstraining schedules the configure, but it is skipped while the parent is not shown or has no output. A
    // client must not draw before its first configure, and some block until it arrives. A configure already
    // scheduled is reused, not sent twice.
    wlr_xdg_surface_schedule_configure(m_popup->base);
  }

  void Popup::handleReposition() {
    unconstrain();
    // Clients can wait for a reposition token before drawing. Keep each request's placement and token until wlroots
    // sends its configure, then schedule the next request through the same configure path.
    m_repositions.push_back(m_popup->scheduled);
    m_popup->scheduled = m_repositions.front();
  }

  void Popup::handleConfigure() {
    if (m_repositions.empty()) {
      return;
    }
    m_repositions.pop_front();
    if (!m_repositions.empty()) {
      m_popup->scheduled = m_repositions.front();
      unconstrain();
    }
  }

  void Popup::handleMap() {
    m_mapping = !m_ownClient;
    // A popup misses every presence change of its owner while unmapped.
    if (const std::optional<Presence> presence = m_model.ports.activity->surfacePresence(m_popup->base->surface);
        presence && m_model.protocols.dskSurfaces.get() != nullptr) {
      m_model.protocols.dskSurfaces->sendPresenceTree(m_popup->base->surface, *presence);
    }
    // Only a grabbing popup owns the keyboard. A toplevel's popup reaches it through its already focused window.
    if (m_popup->seat == nullptr) {
      return;
    }
    if (LayerHost* layer = LayerHost::fromSurface(m_popup->parent)) {
      layer->focusForPopupGrab();
    }
  }

  void Popup::handleDestroy() {
    wl_list_remove(&m_commit.link);
    wl_list_remove(&m_reposition.link);
    wl_list_remove(&m_configure.link);
    wl_list_remove(&m_map.link);
    wl_list_remove(&m_unmap.link);
    wl_list_remove(&m_destroy.link);
    m_commit.link.next = nullptr;
    m_reposition.link.next = nullptr;
    m_configure.link.next = nullptr;
    m_map.link.next = nullptr;
    m_unmap.link.next = nullptr;
    m_destroy.link.next = nullptr;
    delete this;
  }

} // namespace andromeda
