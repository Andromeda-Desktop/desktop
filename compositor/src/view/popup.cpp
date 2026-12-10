#include "view/popup.h"

#include "layer/layer_surface.h"
#include "output/output.h"
#include "scene/node.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <vector>

namespace andromeda {

  namespace {
    std::vector<Popup*>& livePopups() {
      static std::vector<Popup*> popups;
      return popups;
    }
  } // namespace

  void Popup::applyGlassToAll() {
    for (Popup* popup : livePopups()) {
      if (popup->glassState() == nullptr) {
        popup->m_blur.setMaterial(popup->glassMaterial());
      }
    }
  }

  int Popup::pollBackdrops(const Output* output) {
    int recheckMs = 0;
    for (Popup* popup : livePopups()) {
      if (popup->glassState() != nullptr && popup->parentOutput() == output) {
        const int ms = popup->pollBackdrop();
        recheckMs = ms > 0 && (recheckMs == 0 || ms < recheckMs) ? ms : recheckMs;
      }
    }
    return recheckMs;
  }

  Output* Popup::parentOutput() const {
    if (const LayerSurface* layer = LayerSurface::fromSurface(m_popup->parent)) {
      return layer->output();
    }
    const View* view = View::fromSurface(m_popup->parent);
    return view != nullptr ? view->currentOutput() : nullptr;
  }

  const DskSurfaceManager::State* Popup::glassState() const {
    const DskSurfaceManager* dsk = m_server != nullptr ? m_server->dskSurfaces() : nullptr;
    const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_popup->base->surface) : nullptr;
    return state != nullptr && !state->shapes.empty() ? state : nullptr;
  }

  bool Popup::updateShapeGlass(const SurfaceBlurOptions& options) {
    const DskSurfaceManager::State* state = glassState();
    if (state == nullptr) {
      return false;
    }
    const SurfaceMotion& shape = *state->shapes.front();
    m_glass = readDskGlass(*state, shape);
    const auto& clip = shape.value(SurfaceMotion::Property::Clip);
    const double rotation = shape.value(SurfaceMotion::Property::Rotation)[0];
    const wlr_fbox exact{clip[0], clip[1], clip[2], clip[3]};
    const bool motion = state->version >= 27;
    const double opacity = motion ? std::clamp(shape.value(SurfaceMotion::Property::Opacity)[0], 0.0, 1.0) : 1.0;
    const bool pixelAligned = std::ranges::all_of(clip, [](double v) { return v == std::round(v); });
    // A moving or fading shape follows its exact outline; at rest the pixel box keeps one px of corner slack under the client's.
    const bool precise = motion && (opacity < 1.0 || !pixelAligned);
    // A rotated shape's box bounds it; the shader draws its outline.
    const auto x = static_cast<int>(std::floor(exact.x));
    const auto y = static_cast<int>(std::floor(exact.y));
    const wlr_box box = rotation != 0.0 ? SurfaceBlur::rotatedBounds(exact, rotation)
        : precise ? wlr_box{x, y, static_cast<int>(std::ceil(exact.x + exact.width)) - x,
                           static_cast<int>(std::ceil(exact.y + exact.height)) - y}
                  : wlr_box{static_cast<int>(std::lround(clip[0])), static_cast<int>(std::lround(clip[1])),
                            static_cast<int>(std::lround(clip[2])), static_cast<int>(std::lround(clip[3]))};
    const auto cardRadius = static_cast<float>(shape.value(SurfaceMotion::Property::Radius)[0]);
    m_blur.setExactShape(
        precise || rotation != 0.0 ? std::optional<wlr_fbox>{exact} : std::nullopt, cardRadius,
        static_cast<float>(rotation)
    );
    const int radius = precise || rotation != 0.0 ? 0 : static_cast<int>(std::ceil(cardRadius)) + 1;
    const auto alpha = static_cast<float>(opacity);
    m_blur.setAlpha(alpha);
    m_blur.setLiquid(m_glass.liquid);
    m_blur.setClarity(m_glass.clarity);
    m_blur.setRim(m_glass.rim);
    m_blur.setSoftRim(m_glass.softRim);
    m_blur.setLens(m_glass.lens);
    m_blur.setBackdropSampling(m_glass.seeThrough() || (m_glass.tint[3] > 0.0F && m_glass.tint[3] < 1.0F));
    SurfaceBlurOptions shapeOptions = options;
    shapeOptions.enabled = alpha > 0.0F;
    shapeOptions.ignoreAlpha = 0.0F;
    const wlr_box& geometry = m_popup->base->geometry;
    m_blur.update(
        static_cast<wlr_scene_tree*>(m_popup->base->data), m_popup->base->surface,
        wlr_box{0, 0, geometry.width, geometry.height}, geometry, corner_radii_all(radius), &box, shapeOptions
    );
    densityChanged(m_density.retint(m_glass));
    return true;
  }

  int Popup::pollBackdrop() {
    fx_backdrop_luminance sample{};
    if (m_blur.pollBackdrop(&sample)) {
      densityChanged(m_density.sample(m_glass, sample.darkest, sample.brightest));
    }
    constexpr int kBackdropRecheckMs = 16;
    return m_blur.backdropPending() ? kBackdropRecheckMs : 0;
  }

  void Popup::densityChanged(bool glides) {
    const DskSurfaceManager* dsk = m_server != nullptr ? m_server->dskSurfaces() : nullptr;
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
    if (const DskSurfaceManager* dsk = m_server != nullptr ? m_server->dskSurfaces() : nullptr;
        dsk != nullptr && glassState() != nullptr && dsk->tick(m_popup->base->surface, static_cast<uint32_t>(nowMsec))) {
      updateGlass();
    }
    if (m_density.tick(nowMsec)) {
      densityChanged(false);
    }
    return hasActiveAnimations();
  }

  bool Popup::hasActiveAnimations() const {
    if (m_density.animating()) {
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

  Popup::Popup(wlr_xdg_popup* popup, wlr_scene_tree* parentTree, wlr_scene_tree* captureTree, Server* server)
      : m_popup(popup), m_server(server) {
    if (parentTree == nullptr) {
      wlr_xdg_surface* parent = wlr_xdg_surface_try_from_wlr_surface(m_popup->parent);
      assert(parent != nullptr);
      parentTree = static_cast<wlr_scene_tree*>(parent->data);
    }
    m_popup->base->data = wlr_scene_xdg_surface_create(parentTree, m_popup->base);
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
    if (m_server != nullptr) {
      m_server->registerAnimatable(this);
    }
  }

  Popup::~Popup() {
    if (m_server != nullptr) {
      m_server->unregisterAnimatable(this);
    }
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
    self->m_blur.hide();
    self->m_density.reset();
    self->m_repositions.clear();
    self->refreshWindowCapture();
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
    glass::Material material = LayerSurface::fromSurface(m_popup->parent) != nullptr ? configPopoverGlass()
                                                                                       : configGlass(glass::Kind::Menu);
    // Without a dsk shape the card edge is unknown: a rim or lens would trace the square buffer box.
    material.rim = 0.0F;
    material.lens = 0.0F;
    return material;
  }

  void Popup::handleCommit() {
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
  }

  void Popup::updateGlass() {
    const wlr_box& geometry = m_popup->base->geometry;
    SurfaceBlurOptions blurOptions;
    const pixman_region32_t* region = nullptr;
    wlr_surface* surface = m_popup->base->surface;
    if (LayerSurface* layer = LayerSurface::fromSurface(m_popup->parent)) {
      blurOptions = layer->popupBlurOptions();
      region = layer->clientBlurRegion(surface);
    } else if (View* view = View::fromSurface(m_popup->parent)) {
      blurOptions = view->popupBlurOptions();
      region = view->clientBlurRegion(surface);
    }
    // A popup lies over its parent's content, never on the bare wallpaper the optimized blur caches.
    blurOptions.optimized = false;
    // A client blur region turns popup blur on, as it does for windows; it is the exact shape, so no alpha test.
    if (region != nullptr && pixman_region32_not_empty(region)) {
      blurOptions.enabled = true;
      blurOptions.ignoreAlpha = 0.0F;
    } else {
      region = nullptr;
    }
    if (!updateShapeGlass(blurOptions)) {
      m_blur.setAlpha(1.0F);
      m_blur.setExactShape(std::nullopt, 0.0F);
      m_blur.setMaterial(glassMaterial());
      m_blur.update(
        static_cast<wlr_scene_tree*>(m_popup->base->data), surface, wlr_box{0, 0, geometry.width, geometry.height},
          geometry, corner_radii_none(), nullptr, blurOptions, 1.0F, nullptr, region
      );
    }
  }

  void Popup::unconstrain() {
    if (LayerSurface* layer = LayerSurface::fromSurface(m_popup->parent)) {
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
    // A popup misses every presence change of its owner while unmapped.
    if (const std::optional<Presence> presence = m_server->surfacePresence(m_popup->base->surface);
        presence && m_server->dskSurfaces() != nullptr) {
      m_server->dskSurfaces()->sendPresenceTree(m_popup->base->surface, *presence);
    }
    // Only a grabbing popup owns the keyboard. A toplevel's popup reaches it through its already focused window.
    if (m_popup->seat == nullptr) {
      return;
    }
    if (LayerSurface* layer = LayerSurface::fromSurface(m_popup->parent)) {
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
