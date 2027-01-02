#include "surface/dsk_surface.h"
#include "surface/document_peer_registration.h"

#include "dsk-surface-v1-protocol.h"
#include "settings/appearance_settings.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <utility>

namespace andromeda {

  namespace {
    constexpr int kVersion = 42;
    constexpr uint32_t kPropertyCount = SurfaceMotion::kPropertyCount;
    constexpr uint32_t kCurveCount = SurfaceMotion::kCurveCount;
    static_assert(static_cast<uint32_t>(SurfaceMotion::Curve::SpringAdapt) == DSK_SURFACE_V1_CURVE_SPRING_ADAPT);
    constexpr uint32_t kElevationCount = 3;

    constexpr int kElevationPropertySince = 4;
    constexpr int kLiquidPropertySince = 5;
    constexpr int kStrokePropertySince = 7;
    constexpr int kTintPropertySince = 9;
    constexpr int kShapePropertiesSince = 10;
    constexpr int kBlurPropertySince = 15;
    constexpr int kSoloPropertySince = 18;
    constexpr int kRotationPropertySince = 22;
    constexpr int kCornersPropertySince = 23;
    constexpr int kGlassPropertySince = 24;
    constexpr int kSoftRimPropertySince = 26;
    constexpr int kRolePropertiesSince = 32;

    bool validProperty(wl_resource* resource, uint32_t property) {
      const int version = wl_resource_get_version(resource);
      return property < kPropertyCount
          && (property != static_cast<uint32_t>(SurfaceMotion::Property::Elevation) || version >= kElevationPropertySince)
          && (property != static_cast<uint32_t>(SurfaceMotion::Property::Liquid) || version >= kLiquidPropertySince)
          && (property != static_cast<uint32_t>(SurfaceMotion::Property::Stroke) || version >= kStrokePropertySince)
          && (property != static_cast<uint32_t>(SurfaceMotion::Property::Tint) || version >= kTintPropertySince)
          && (property < static_cast<uint32_t>(SurfaceMotion::Property::Join) || version >= kShapePropertiesSince)
          && (property != static_cast<uint32_t>(SurfaceMotion::Property::Blur) || version >= kBlurPropertySince)
          && (property != static_cast<uint32_t>(SurfaceMotion::Property::Solo) || version >= kSoloPropertySince)
          && (property != static_cast<uint32_t>(SurfaceMotion::Property::Rotation) || version >= kRotationPropertySince)
          && (property != static_cast<uint32_t>(SurfaceMotion::Property::Corners) || version >= kCornersPropertySince)
          && (property != static_cast<uint32_t>(SurfaceMotion::Property::Glass) || version >= kGlassPropertySince)
          && (property != static_cast<uint32_t>(SurfaceMotion::Property::SoftRim) || version >= kSoftRimPropertySince)
          && (property < static_cast<uint32_t>(SurfaceMotion::Property::Role) || version >= kRolePropertiesSince);
    }

    SurfaceMotion::Value toValue(int32_t a, int32_t b, int32_t c, int32_t d) {
      return {wl_fixed_to_double(a), wl_fixed_to_double(b), wl_fixed_to_double(c), wl_fixed_to_double(d)};
    }

    uint32_t startMs(const SurfaceMotion::Event& event, uint32_t tickMs) {
      return tickMs - static_cast<uint32_t>(std::lround(event.leadMs));
    }
  } // namespace

  const struct dsk_surface_manager_v1_interface DskSurfaceManager::kManagerImplementation = {
      .destroy = handleManagerDestroy,
      .get_surface = handleGetSurface,
      .get_tracker = handleGetTracker,
  };

  const struct dsk_surface_v1_interface DskSurfaceManager::kSurfaceImplementation = {
      .destroy = handleSurfaceDestroy,
      .set_elevation = handleSetElevation,
      .set = handleSet,
      .animate = handleAnimate,
      .set_clip_from = handleSetClipFrom,
      .set_visible_region = handleSetVisibleRegion,
      .get_shape = handleGetShape,
      .launch_from = handleLaunchFrom,
      .set_glass_mask = handleSetGlassMask,
      .set_secure = handleSetSecure,
      .set_content_region = handleSetContentRegion,
      .window_icon = handleWindowIcon,
      .set_backdrop_probe = handleSetBackdropProbe,
      .set_backdrop_probe_rect = handleSetBackdropProbeRect,
      .watch_frame = handleWatchFrame,
      .register_document_receiver = handleRegisterDocumentReceiver,
      .offer_document_open = handleOfferDocumentOpen,
      .observe_document_open = handleObserveDocumentOpen,
      .request_attention = handleRequestAttention,
      .announce_glass = handleAnnounceGlass,
      .set_glass_mask_shape = handleSetGlassMaskShape,
      .set_glass_mask_front = handleSetGlassMaskFront,
      .set_capture_excluded = handleSetCaptureExcluded,
      .set_glass_mask_opacity = handleSetGlassMaskOpacity,
      .set_content_cover = handleSetContentCover,
      .set_glass_mask_frost = handleSetGlassMaskFrost,
      .fade_out_on_unlock = handleFadeOutOnUnlock,
  };

  const struct dsk_shape_v1_interface DskSurfaceManager::kShapeImplementation = {
      .destroy = handleShapeDestroy,
      .set = handleShapeSet,
      .animate = handleShapeAnimate,
      .loop = handleShapeLoop,
  };

  const wlr_addon_interface DskSurfaceManager::kAddonInterface = {
      .name = "andromeda_dsk_surface",
      .destroy = handleAddonDestroy,
  };

  DskSurfaceManager::DskSurfaceManager(wl_display* display) {
    wl_list_init(&m_managers);
    m_global = wl_global_create(display, &dsk_surface_manager_v1_interface, kVersion, this, bind);
  }

  void DskSurfaceManager::setInterfaceScale(double scale) {
    const auto wire = static_cast<uint32_t>(std::lround(scale * 10000.0));
    if (std::exchange(m_interfaceScale, wire) == wire) {
      return;
    }
    wl_resource* manager = nullptr;
    wl_resource_for_each(manager, &m_managers) { sendInterfaceScale(manager); }
  }

  void DskSurfaceManager::sendInterfaceScale(wl_resource* manager) const {
    if (m_interfaceScale && wl_resource_get_version(manager) >= DSK_SURFACE_MANAGER_V1_INTERFACE_SCALE_SINCE_VERSION) {
      dsk_surface_manager_v1_send_interface_scale(manager, *m_interfaceScale);
    }
  }

  DskSurfaceManager::~DskSurfaceManager() {
    // The clients that hold them may leave later.
    wl_resource* manager = nullptr;
    wl_resource* next = nullptr;
    wl_resource_for_each_safe(manager, next, &m_managers) {
      wl_list_remove(wl_resource_get_link(manager));
      wl_list_init(wl_resource_get_link(manager));
    }
    for (const auto& tail : m_tails) {
      wl_list_remove(&tail->commit.link);
      wl_list_remove(&tail->destroy.link);
    }
    for (const auto& [buffer, entry] : m_secureCopies) {
      wl_list_remove(&entry->destroy.link);
      if (entry->kind == SecureCopy::Kind::Mirror) {
        wl_list_remove(&entry->sourceDestroy.link);
      }
    }
    if (m_global != nullptr) {
      wl_global_destroy(m_global);
    }
  }

  wlr_surface* DskSurfaceManager::registeredDocumentReceiver(std::string_view registration) const {
    if (!document_peer::validRegistration(registration)) return nullptr;
    const auto found = m_documentRegistrations.find(std::string(registration));
    if (found == m_documentRegistrations.end() || !m_documentReceiverPolicy) return nullptr;
    auto* root = found->second->surface;
    return m_documentReceiverPolicy(root) ? root : nullptr;
  }

  void DskSurfaceManager::handleRegisterDocumentReceiver(wl_client*, wl_resource* resource) {
    auto* surface = fromResource(resource);
    if (surface == nullptr) return;
    auto* manager = surface->manager;
    if (!manager->m_documentReceiverPolicy || !manager->m_documentReceiverPolicy(surface->surface)) {
      dsk_surface_v1_send_document_receiver(resource, "");
      return;
    }
    if (surface->documentRegistration.empty()) {
      auto id = document_peer::createRegistration();
      if (!id.empty() && manager->m_documentRegistrations.emplace(id, surface).second) {
        surface->documentRegistration = std::move(id);
      }
    }
    dsk_surface_v1_send_document_receiver(resource, surface->documentRegistration.c_str());
  }

  void DskSurfaceManager::handleOfferDocumentOpen(
      wl_client* client, wl_resource* resource, const char* token, const char* registration
  ) {
    auto* state = fromResource(resource);
    if (state == nullptr) return;
    auto& offer = state->manager->m_documentOffer;
    dsk_surface_v1_send_document_offer(resource, offer && token != nullptr && registration != nullptr
        && std::string_view(token).size() <= 256 && document_peer::validRegistration(registration)
        ? offer(*client, state->surface, token, registration) : uint32_t{DSK_SURFACE_V1_DOCUMENT_OFFER_STATUS_REJECTED});
  }

  void DskSurfaceManager::handleObserveDocumentOpen(wl_client* client, wl_resource* resource, const char* token) {
    auto* state = fromResource(resource);
    if (state == nullptr || state->documentWatchSubmitted) return;
    state->documentWatchSubmitted = true;
    auto* manager = state->manager;
    if (!manager->m_watchDocument || !manager->m_documentSessionGeneration
        || token == nullptr || std::string_view(token).size() > 256) {
      dsk_surface_v1_send_document_observer(resource, 0);
      return;
    }
    auto reply = std::make_shared<FirstMapPlacementReply>();
    if (!manager->m_watchDocument(state->surface, token, reply)) {
      dsk_surface_v1_send_document_observer(resource, 0);
      return;
    }
    state->documentReply = std::move(reply);
    state->documentTimeout = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    state->documentTimer = wl_event_loop_add_timer(
        wl_display_get_event_loop(wl_client_get_display(client)), pollDocumentPlacement, state
    );
    if (state->documentTimer == nullptr) {
      state->documentReply.reset();
      dsk_surface_v1_send_document_observer(resource, 0);
      return;
    }
    dsk_surface_v1_send_document_observer(resource, 1);
    pollDocumentPlacement(state);
  }

  int DskSurfaceManager::pollDocumentPlacement(void* data) {
    auto* state = static_cast<Surface*>(data);
    const auto answer = state->documentReply->take(state->manager->m_documentSessionGeneration());
    if (answer || state->documentTimer == nullptr || std::chrono::steady_clock::now() >= state->documentTimeout
        || wl_event_source_timer_update(state->documentTimer, 12) < 0) {
      if (state->documentTimer != nullptr) wl_event_source_remove(state->documentTimer);
      state->documentTimer = nullptr;
      state->documentReply.reset();
      dsk_surface_v1_send_document_placement(state->resource, answer.value_or(false) ? 1u : 0u);
    }
    return 0;
  }

  void DskSurfaceManager::handleRequestAttention(wl_client*, wl_resource* resource) {
    auto* state = fromResource(resource);
    if (state != nullptr && state->manager->m_attentionHandler) {
      state->manager->m_attentionHandler(state->surface);
    }
  }

  void DskSurfaceManager::handleWatchFrame(wl_client*, wl_resource* resource, uint32_t contentCard) {
    // A role hint, not buffer state. The initial configure must see it regardless of surface listener order.
    if (Surface* state = fromResource(resource); state != nullptr && !state->current.cardFrame.has_value()) {
      state->current.cardFrame = contentCard == 1;
    }
  }

  void DskSurfaceManager::sendFrameRadius(wlr_surface* surface, int radius) const {
    wlr_addon* addon = wlr_addon_find(&surface->addons, this, &kAddonInterface);
    if (addon == nullptr) {
      return;
    }
    Surface* state = wl_container_of(addon, state, addon);
    if (state->current.frameRadius == radius || !state->current.cardFrame.has_value()
        || state->current.version < DSK_SURFACE_V1_FRAME_RADIUS_SINCE_VERSION) {
      return;
    }
    state->current.frameRadius = radius;
    dsk_surface_v1_send_frame_radius(state->resource, static_cast<uint32_t>(radius));
  }

  void DskSurfaceManager::sendDensity(wlr_surface* surface, float density) const {
    wlr_addon* addon = wlr_addon_find(&surface->addons, this, &kAddonInterface);
    if (addon == nullptr) {
      return;
    }
    Surface* state = wl_container_of(addon, state, addon);
    if (state->current.density == density
        || wl_resource_get_version(state->resource) < DSK_SURFACE_V1_DENSITY_SINCE_VERSION) {
      return;
    }
    state->current.density = density;
    dsk_surface_v1_send_density(state->resource, wl_fixed_from_double(density));
  }

  void DskSurfaceManager::sendLuminance(wlr_surface* surface, float luminance) const {
    wlr_addon* addon = wlr_addon_find(&surface->addons, this, &kAddonInterface);
    if (addon == nullptr) {
      return;
    }
    Surface* state = wl_container_of(addon, state, addon);
    if (wl_resource_get_version(state->resource) < DSK_SURFACE_V1_BACKDROP_LUMINANCE_SINCE_VERSION) {
      return;
    }
    dsk_surface_v1_send_backdrop_luminance(state->resource, wl_fixed_from_double(luminance));
  }

  void DskSurfaceManager::sendRange(wlr_surface* surface, float darkest, float brightest) const {
    wlr_addon* addon = wlr_addon_find(&surface->addons, this, &kAddonInterface);
    if (addon == nullptr) {
      return;
    }
    Surface* state = wl_container_of(addon, state, addon);
    if (wl_resource_get_version(state->resource) < DSK_SURFACE_V1_BACKDROP_RANGE_SINCE_VERSION) {
      return;
    }
    dsk_surface_v1_send_backdrop_range(
        state->resource, wl_fixed_from_double(darkest), wl_fixed_from_double(brightest)
    );
  }

  void DskSurfaceManager::sendInk(wlr_surface* surface, uint64_t identity, glass::Ink ink, bool animate) const {
    wlr_addon* addon = wlr_addon_find(&surface->addons, this, &kAddonInterface);
    if (addon == nullptr) {
      return;
    }
    Surface* state = wl_container_of(addon, state, addon);
    if (state->current.version < DSK_SURFACE_V1_INK_SINCE_VERSION) {
      return;
    }
    wl_resource* shape = nullptr;
    if (identity != 0) {
      const auto it = std::ranges::find(state->shapes, identity, [](const auto& s) { return s->motion.identity; });
      if (it == state->shapes.end()) {
        return;
      }
      shape = (*it)->resource;
    }
    dsk_surface_v1_send_ink(
        state->resource, shape,
        ink == glass::Ink::Black ? DSK_SURFACE_V1_GLASS_INK_BLACK : DSK_SURFACE_V1_GLASS_INK_WHITE, animate ? 1 : 0
    );
  }

  void DskSurfaceManager::sendGlassMaskInk(wlr_surface* surface, glass::Ink ink, bool animate) const {
    wlr_addon* addon = wlr_addon_find(&surface->addons, this, &kAddonInterface);
    if (addon == nullptr) {
      return;
    }
    Surface* state = wl_container_of(addon, state, addon);
    if (wl_resource_get_version(state->resource) < DSK_SURFACE_V1_GLASS_MASK_INK_SINCE_VERSION) {
      return;
    }
    dsk_surface_v1_send_glass_mask_ink(
        state->resource, ink == glass::Ink::Black ? DSK_SURFACE_V1_GLASS_INK_BLACK : DSK_SURFACE_V1_GLASS_INK_WHITE,
        animate ? 1 : 0
    );
  }

  void DskSurfaceManager::sendPresence(wlr_surface* surface, Presence presence) const {
    wlr_addon* addon = wlr_addon_find(&surface->addons, this, &kAddonInterface);
    if (addon == nullptr) {
      return;
    }
    Surface* state = wl_container_of(addon, state, addon);
    if (state->current.presence == presence
        || wl_resource_get_version(state->resource) < DSK_SURFACE_V1_PRESENCE_SINCE_VERSION) {
      return;
    }
    state->current.presence = presence;
    dsk_surface_v1_send_presence(state->resource, static_cast<uint32_t>(presence));
  }

  void DskSurfaceManager::sendMoving(wlr_surface* surface, bool moving) const {
    wlr_addon* addon = wlr_addon_find(&surface->addons, this, &kAddonInterface);
    if (addon == nullptr) {
      return;
    }
    Surface* state = wl_container_of(addon, state, addon);
    if (state->current.moving == moving
        || wl_resource_get_version(state->resource) < DSK_SURFACE_V1_MOVING_SINCE_VERSION) {
      return;
    }
    state->current.moving = moving;
    dsk_surface_v1_send_moving(state->resource, moving ? 1 : 0);
  }

  void DskSurfaceManager::sendPresenceTree(wlr_surface* root, Presence presence) const {
    struct Send {
      const DskSurfaceManager* manager;
      Presence presence;
    } send{.manager = this, .presence = presence};
    const auto each = [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* data) {
      const auto* send = static_cast<const Send*>(data);
      send->manager->sendPresence(surface, send->presence);
    };
    if (wlr_xdg_surface* xdg = wlr_xdg_surface_try_from_wlr_surface(root)) {
      wlr_xdg_surface_for_each_surface(xdg, each, &send);
    } else if (wlr_layer_surface_v1* layer = wlr_layer_surface_v1_try_from_wlr_surface(root)) {
      wlr_layer_surface_v1_for_each_surface(layer, each, &send);
    } else {
      wlr_surface_for_each_surface(root, each, &send);
    }
  }

  DskSurfaceManager::State* DskSurfaceManager::state(wlr_surface* surface) const {
    wlr_addon* addon = wlr_addon_find(&surface->addons, this, &kAddonInterface);
    if (addon == nullptr) {
      return nullptr;
    }
    Surface* state = wl_container_of(addon, state, addon);
    return &state->current;
  }

  void DskSurfaceManager::addTail(wlr_surface* surface, bool secure, bool captureExcluded) {
    auto tail = std::make_unique<Tail>(Tail{
        .manager = this,
        .surface = surface,
        .seq = surface->pending.seq,
        .secure = secure,
        .captureExcluded = captureExcluded,
        .commit = {},
        .destroy = {},
    });
    tail->commit.notify = [](wl_listener* listener, void* /*data*/) {
      Tail* self = wl_container_of(listener, self, commit);
      if (static_cast<int32_t>(self->surface->current.seq - self->seq) >= 0) {
        self->manager->endTail(self, true);
      }
    };
    wl_signal_add(&surface->events.commit, &tail->commit);
    tail->destroy.notify = [](wl_listener* listener, void* /*data*/) {
      Tail* self = wl_container_of(listener, self, destroy);
      self->manager->endTail(self, false);
    };
    wl_signal_add(&surface->events.destroy, &tail->destroy);
    m_tails.push_back(std::move(tail));
  }

  void DskSurfaceManager::endTail(Tail* tail, bool surfaceAlive) {
    wlr_surface* surface = tail->surface;
    const bool secure = tail->secure;
    const bool excluded = tail->captureExcluded;
    wl_list_remove(&tail->commit.link);
    wl_list_remove(&tail->destroy.link);
    std::erase_if(m_tails, [tail](const auto& entry) { return entry.get() == tail; });
    if (secure) {
      --m_secureCount;
      if (surfaceAlive && m_secureHandler) {
        m_secureHandler(surface, false);
      }
    }
    if (excluded) {
      releaseCaptureExclusion(surface);
      if (surfaceAlive) {
        syncMirrorExclusion();
        if (m_captureExclusionHandler) {
          m_captureExclusionHandler(surface);
        }
      }
    }
  }

  void DskSurfaceManager::releaseCaptureExclusion(wlr_surface* surface) {
    if (const auto entry = m_captureExcluded.find(surface); entry != m_captureExcluded.end()) {
      m_captureExcluded.erase(entry);
    }
  }

  bool DskSurfaceManager::secure(wlr_surface* surface) const {
    const State* current = state(surface);
    return (current != nullptr && current->secure)
        || std::ranges::any_of(m_tails, [surface](const auto& tail) {
             return tail->surface == surface && tail->secure;
           });
  }

  bool DskSurfaceManager::secureTree(wlr_surface* surface) const {
    while (surface != nullptr) {
      if (secure(surface)) {
        return true;
      }
      if (const wlr_subsurface* subsurface = wlr_subsurface_try_from_wlr_surface(surface)) {
        surface = subsurface->parent;
      } else if (const wlr_xdg_popup* popup = wlr_xdg_popup_try_from_wlr_surface(surface)) {
        surface = popup->parent;
      } else {
        surface = nullptr;
      }
    }
    return false;
  }

  void DskSurfaceManager::markSecureCopy(wlr_scene_buffer* copy) { addCopy(copy, nullptr); }

  void DskSurfaceManager::setSecureCopy(wlr_scene_buffer* copy, bool secure) {
    if (secure) {
      addCopy(copy, nullptr);
      return;
    }
    const auto it = m_secureCopies.find(copy);
    if (it != m_secureCopies.end() && it->second->kind == SecureCopy::Kind::Fixed) {
      wl_list_remove(&it->second->destroy.link);
      --m_fixedCopies;
      m_secureCopies.erase(it);
    }
  }

  void DskSurfaceManager::markMirror(wlr_scene_buffer* copy, wlr_surface* source) { addCopy(copy, source); }

  void DskSurfaceManager::addCopy(wlr_scene_buffer* copy, wlr_surface* source) {
    using Kind = SecureCopy::Kind;
    if (m_secureCopies.contains(copy)) {
      return;
    }
    auto entry = std::make_unique<SecureCopy>(SecureCopy{
        .manager = this,
        .buffer = copy,
        .kind = source != nullptr ? Kind::Mirror : Kind::Fixed,
        .source = source,
        .destroy = {},
        .sourceDestroy = {},
    });
    entry->destroy.notify = [](wl_listener* listener, void* /*data*/) {
      SecureCopy* self = wl_container_of(listener, self, destroy);
      wl_list_remove(&self->destroy.link);
      if (self->kind == Kind::Mirror) {
        wl_list_remove(&self->sourceDestroy.link);
      } else {
        --self->manager->m_fixedCopies;
      }
      self->manager->m_secureCopies.erase(self->buffer);
    };
    wl_signal_add(&copy->node.events.destroy, &entry->destroy);
    if (source != nullptr) {
      // The dsk_surface_v1 state goes after the surface's destroy signal, so secureTree still answers here.
      entry->sourceDestroy.notify = [](wl_listener* listener, void* /*data*/) {
        SecureCopy* self = wl_container_of(listener, self, sourceDestroy);
        wl_list_remove(&self->sourceDestroy.link);
        DskSurfaceManager* manager = self->manager;
        if (manager->secureTree(self->source)) {
          self->kind = Kind::Fixed;
          self->source = nullptr;
          ++manager->m_fixedCopies;
          return;
        }
        wl_list_remove(&self->destroy.link);
        manager->m_secureCopies.erase(self->buffer);
      };
      wl_signal_add(&source->events.destroy, &entry->sourceDestroy);
      wlr_scene_node_set_capture_excluded(&copy->node, captureExcludedTree(source));
    } else {
      ++m_fixedCopies;
    }
    m_secureCopies.emplace(copy, std::move(entry));
  }

  bool DskSurfaceManager::captureExcludedTree(wlr_surface* surface) const {
    while (surface != nullptr && !m_captureExcluded.empty()) {
      wlr_surface* root = wlr_surface_get_root_surface(surface);
      if (std::ranges::any_of(m_captureExcluded, [root](wlr_surface* other) {
            return wlr_surface_get_root_surface(other) == root;
          })) {
        return true;
      }
      const wlr_xdg_popup* popup = wlr_xdg_popup_try_from_wlr_surface(root);
      surface = popup != nullptr ? popup->parent : nullptr;
    }
    return false;
  }

  void DskSurfaceManager::syncMirrorExclusion() const {
    for (const auto& [buffer, copy] : m_secureCopies) {
      if (copy->kind == SecureCopy::Kind::Mirror) {
        wlr_scene_node_set_capture_excluded(&copy->buffer->node, captureExcludedTree(copy->source));
      }
    }
  }

  bool DskSurfaceManager::secureCopy(const wlr_scene_buffer* buffer) const {
    const auto it = m_secureCopies.find(buffer);
    return it != m_secureCopies.end() && (it->second->kind == SecureCopy::Kind::Fixed || secureTree(it->second->source));
  }

  bool DskSurfaceManager::tracks(const Tracker& tracker, wlr_surface* surface) {
    return tracker.surface == surface
        || std::ranges::any_of(tracker.current.bindings, [surface](const Binding& binding) {
             return binding.target->surface == surface;
           });
  }

  bool DskSurfaceManager::tick(wlr_surface* surface, double nowMs) const {
    bool changed = false;
    // Protocol times are CLOCK_MONOTONIC ms that wrap at 32 bits.
    const auto eventMs = static_cast<uint32_t>(static_cast<uint64_t>(nowMs));
    // A tracker ticks from its own surface and from each bound one; the second tick in a frame has dt 0.
    for (Tracker* tracker : m_trackers) {
      if (tracks(*tracker, surface) && tracker->motion.tick(nowMs)) {
        applyTracker(*tracker, eventMs);
        changed = true;
      }
    }
    wlr_addon* addon = wlr_addon_find(&surface->addons, this, &kAddonInterface);
    if (addon == nullptr) {
      return changed;
    }
    Surface* state = wl_container_of(addon, state, addon);
    changed = state->current.motion.tick(nowMs) || changed;
    sendEvents(*state, eventMs);
    for (Shape* shape : state->shapes) {
      changed = shape->motion.tick(nowMs) || changed;
      sendShapeEvents(*shape, eventMs);
    }
    return changed;
  }

  bool DskSurfaceManager::driven(wlr_surface* surface) const {
    return std::ranges::any_of(m_trackers, [surface](const Tracker* tracker) {
      return tracker->motion.phase() != TrackerMotion::Phase::Idle && tracks(*tracker, surface);
    });
  }

  void DskSurfaceManager::sendEvents(Surface& state, uint32_t timeMs) {
    for (const SurfaceMotion::Event& event : state.current.motion.takeEvents()) {
      if (event.kind == SurfaceMotion::Event::Kind::Started) {
        dsk_surface_v1_send_started(state.resource, event.serial, startMs(event, timeMs));
      } else {
        dsk_surface_v1_send_done(state.resource, event.serial, static_cast<uint32_t>(event.reason));
      }
    }
  }

  void DskSurfaceManager::sendShapeEvents(Shape& shape, uint32_t timeMs) {
    for (const SurfaceMotion::Event& event : shape.motion.takeEvents()) {
      if (event.kind == SurfaceMotion::Event::Kind::Started) {
        dsk_shape_v1_send_started(shape.resource, event.serial, startMs(event, timeMs));
      } else {
        dsk_shape_v1_send_done(shape.resource, event.serial, static_cast<uint32_t>(event.reason));
      }
    }
  }

  DskSurfaceManager::Surface* DskSurfaceManager::fromResource(wl_resource* resource) {
    auto* state = static_cast<Surface*>(wl_resource_get_user_data(resource));
    if (state == nullptr) {
      wl_resource_post_error(resource, DSK_SURFACE_V1_ERROR_DEFUNCT, "the surface has been destroyed");
    }
    return state;
  }

  void DskSurfaceManager::bind(wl_client* client, void* data, uint32_t version, uint32_t id) {
    wl_resource* resource =
        wl_resource_create(client, &dsk_surface_manager_v1_interface, static_cast<int>(version), id);
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    auto* self = static_cast<DskSurfaceManager*>(data);
    wl_resource_set_implementation(resource, &kManagerImplementation, data, [](wl_resource* gone) {
      wl_list_remove(wl_resource_get_link(gone));
    });
    wl_list_insert(&self->m_managers, wl_resource_get_link(resource));
    self->sendInterfaceScale(resource);
  }

  void DskSurfaceManager::handleManagerDestroy(wl_client* /*client*/, wl_resource* resource) {
    wl_resource_destroy(resource);
  }

  void DskSurfaceManager::handleGetSurface(
      wl_client* client, wl_resource* resource, uint32_t id, wl_resource* surfaceResource
  ) {
    auto* self = static_cast<DskSurfaceManager*>(wl_resource_get_user_data(resource));
    wlr_surface* surface = wlr_surface_from_resource(surfaceResource);
    if (wlr_addon_find(&surface->addons, self, &kAddonInterface) != nullptr) {
      wl_resource_post_error(
          resource, DSK_SURFACE_MANAGER_V1_ERROR_ALREADY_EXTENDED, "the surface already has a dsk_surface_v1"
      );
      return;
    }
    wl_resource* object = wl_resource_create(client, &dsk_surface_v1_interface, wl_resource_get_version(resource), id);
    if (object == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    auto* state = new Surface{.manager = self, .resource = object, .surface = surface};
    state->current.version = wl_resource_get_version(object);
    wlr_addon_init(&state->addon, &surface->addons, self, &kAddonInterface);
    state->clientCommit.notify = handleClientCommit;
    wl_signal_add(&surface->events.client_commit, &state->clientCommit);
    state->commit.notify = handleCommit;
    // First of the commit listeners, so the role and scene handlers see the motion of the state they apply.
    wl_list_insert(&surface->events.commit.listener_list, &state->commit.link);
    wl_resource_set_implementation(object, &kSurfaceImplementation, state, handleSurfaceResourceDestroyed);
    if (self->m_presenceLookup) {
      if (const std::optional<Presence> presence = self->m_presenceLookup(surface)) {
        self->sendPresence(surface, *presence);
      }
    }
  }

  void DskSurfaceManager::handleGetTracker(
      wl_client* client, wl_resource* resource, uint32_t id, wl_resource* surfaceResource
  ) {
    auto* self = static_cast<DskSurfaceManager*>(wl_resource_get_user_data(resource));
    wl_resource* object = wl_resource_create(client, &dsk_tracker_v1_interface, wl_resource_get_version(resource), id);
    if (object == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    auto* tracker = new Tracker{.manager = self, .resource = object, .surface = wlr_surface_from_resource(surfaceResource)};
    tracker->clientCommit.notify = handleTrackerCommit;
    wl_signal_add(&tracker->surface->events.client_commit, &tracker->clientCommit);
    tracker->surfaceDestroy.notify = handleTrackerSurfaceDestroy;
    wl_signal_add(&tracker->surface->events.destroy, &tracker->surfaceDestroy);
    self->m_trackers.push_back(tracker);
    wl_resource_set_implementation(object, &kTrackerImplementation, tracker, handleTrackerResourceDestroyed);
  }

  void DskSurfaceManager::handleSurfaceDestroy(wl_client* /*client*/, wl_resource* resource) {
    wl_resource_destroy(resource);
  }

  void DskSurfaceManager::handleSetElevation(wl_client* /*client*/, wl_resource* resource, uint32_t level) {
    Surface* state = fromResource(resource);
    if (state == nullptr) {
      return;
    }
    if (level >= kElevationCount) {
      wl_resource_post_error(resource, DSK_SURFACE_V1_ERROR_INVALID_VALUE, "invalid elevation %u", level);
      return;
    }
    state->pending.push_back(
        {.kind = Op::Kind::Set,
         .serial = 0,
         .property = SurfaceMotion::Property::Elevation,
         .curve = SurfaceMotion::Curve::None,
         .value = {static_cast<double>(level), 0.0, 0.0, 0.0},
         .loop = {}}
    );
  }

  void DskSurfaceManager::handleSet(
      wl_client* /*client*/, wl_resource* resource, uint32_t property, int32_t a, int32_t b, int32_t c, int32_t d
  ) {
    Surface* state = fromResource(resource);
    if (state == nullptr) {
      return;
    }
    if (!validProperty(resource, property)) {
      wl_resource_post_error(resource, DSK_SURFACE_V1_ERROR_INVALID_VALUE, "invalid property %u", property);
      return;
    }
    state->pending.push_back(
        {.kind = Op::Kind::Set,
         .serial = 0,
         .property = static_cast<SurfaceMotion::Property>(property),
         .curve = SurfaceMotion::Curve::None,
         .value = toValue(a, b, c, d),
         .loop = {}}
    );
  }

  void DskSurfaceManager::handleSetClipFrom(
      wl_client* /*client*/, wl_resource* resource, wl_resource* source, int32_t x, int32_t y, int32_t width,
      int32_t height
  ) {
    Surface* state = fromResource(resource);
    if (state == nullptr || !state->manager->m_originLookup) {
      return;
    }
    // The source is mapped already; this surface may map with this very commit, so its origin is read then.
    wlr_surface* sourceSurface = wlr_surface_from_resource(source);
    const auto from = sourceSurface->mapped ? state->manager->m_originLookup(sourceSurface) : std::nullopt;
    if (!from) {
      return;
    }
    state->pending.push_back(
        {.kind = Op::Kind::ClipFrom,
         .serial = 0,
         .property = SurfaceMotion::Property::Clip,
         .curve = SurfaceMotion::Curve::None,
         .value = {wl_fixed_to_double(x) + from->first, wl_fixed_to_double(y) + from->second,
                   wl_fixed_to_double(width), wl_fixed_to_double(height)},
         .loop = {}}
    );
  }

  void DskSurfaceManager::handleAnimate(
      wl_client* /*client*/, wl_resource* resource, uint32_t serial, uint32_t property, uint32_t curve, int32_t a,
      int32_t b, int32_t c, int32_t d
  ) {
    Surface* state = fromResource(resource);
    if (state == nullptr) {
      return;
    }
    if (!validProperty(resource, property) || curve >= kCurveCount) {
      wl_resource_post_error(
          resource, DSK_SURFACE_V1_ERROR_INVALID_VALUE, "invalid property %u or curve %u", property, curve
      );
      return;
    }
    state->pending.push_back(
        {.kind = Op::Kind::Animate,
         .serial = serial,
         .property = static_cast<SurfaceMotion::Property>(property),
         .curve = static_cast<SurfaceMotion::Curve>(curve),
         .value = toValue(a, b, c, d),
         .loop = {}}
    );
  }

  namespace {
    // A wl_region as boxes; null means the whole surface.
    std::optional<std::vector<pixman_box32_t>> regionBoxes(wl_resource* region) {
      if (region == nullptr) {
        return std::nullopt;
      }
      int count = 0;
      const pixman_box32_t* boxes = pixman_region32_rectangles(wlr_region_from_resource(region), &count);
      return std::vector<pixman_box32_t>(boxes, boxes + count);
    }
  } // namespace

  void DskSurfaceManager::handleSetVisibleRegion(wl_client* /*client*/, wl_resource* resource, wl_resource* region) {
    if (Surface* state = fromResource(resource)) {
      state->pendingVisibleRegion = regionBoxes(region);
    }
  }

  void DskSurfaceManager::handleSetContentRegion(wl_client* /*client*/, wl_resource* resource, wl_resource* region) {
    if (Surface* state = fromResource(resource)) {
      state->pendingContentRegion = regionBoxes(region);
    }
  }

  void DskSurfaceManager::handleSetGlassMask(
      wl_client* /*client*/, wl_resource* resource, wl_resource* buffer, int32_t x, int32_t y, int32_t width,
      int32_t height
  ) {
    Surface* state = fromResource(resource);
    if (state == nullptr) {
      return;
    }
    wlr_buffer* locked = buffer != nullptr ? wlr_buffer_try_from_resource(buffer) : nullptr;
    if (buffer != nullptr && locked == nullptr) {
      wl_resource_post_error(resource, WL_DISPLAY_ERROR_INVALID_OBJECT, "set_glass_mask needs a wl_shm buffer");
      return;
    }
    if (state->pendingGlassMask != nullptr) {
      wlr_buffer_unlock(state->pendingGlassMask);
    }
    state->pendingGlassMaskSet = true;
    state->pendingGlassMask = locked;
    state->pendingGlassMaskBox = {x, y, std::max(0, width), std::max(0, height)};
  }

  void DskSurfaceManager::handleSetGlassMaskShape(
      wl_client* /*client*/, wl_resource* resource, wl_fixed_t spread, wl_fixed_t thickness
  ) {
    Surface* state = fromResource(resource);
    if (state == nullptr) {
      return;
    }
    if (spread <= 0 || thickness <= 0) {
      wl_resource_post_error(
          resource, DSK_SURFACE_V1_ERROR_INVALID_VALUE, "set_glass_mask_shape needs a positive spread and thickness"
      );
      return;
    }
    state->pendingGlassMaskShape = {
        .spread = static_cast<float>(wl_fixed_to_double(spread)),
        .thickness = static_cast<float>(wl_fixed_to_double(thickness)),
    };
  }

  void DskSurfaceManager::handleSetGlassMaskFront(wl_client* /*client*/, wl_resource* resource, wl_resource* buffer) {
    Surface* state = fromResource(resource);
    if (state == nullptr) {
      return;
    }
    wlr_buffer* locked = buffer != nullptr ? wlr_buffer_try_from_resource(buffer) : nullptr;
    if (buffer != nullptr && locked == nullptr) {
      wl_resource_post_error(resource, WL_DISPLAY_ERROR_INVALID_OBJECT, "set_glass_mask_front needs a wl_shm buffer");
      return;
    }
    if (state->pendingGlassMaskFront != nullptr) {
      wlr_buffer_unlock(state->pendingGlassMaskFront);
    }
    state->pendingGlassMaskFrontSet = true;
    state->pendingGlassMaskFront = locked;
  }

  void DskSurfaceManager::handleSetGlassMaskOpacity(wl_client* /*client*/, wl_resource* resource, wl_fixed_t opacity) {
    if (Surface* state = fromResource(resource)) {
      state->pendingGlassMaskOpacity = std::clamp(static_cast<float>(wl_fixed_to_double(opacity)), 0.0F, 1.0F);
    }
  }

  void DskSurfaceManager::handleSetGlassMaskFrost(wl_client* /*client*/, wl_resource* resource, wl_fixed_t frost) {
    if (Surface* state = fromResource(resource)) {
      state->pendingGlassMaskFrost = std::clamp(static_cast<float>(wl_fixed_to_double(frost)), 0.0F, 1.0F);
    }
  }

  void DskSurfaceManager::handleFadeOutOnUnlock(wl_client* /*client*/, wl_resource* resource) {
    if (Surface* state = fromResource(resource)) {
      state->current.fadesOnUnlock = true;
    }
  }

  void DskSurfaceManager::handleSetContentCover(
      wl_client* /*client*/, wl_resource* resource, uint32_t edge, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width,
      wl_fixed_t height
  ) {
    Surface* state = fromResource(resource);
    if (state == nullptr) {
      return;
    }
    const bool on = edge != DSK_SURFACE_V1_COVER_EDGE_NONE;
    if (edge > DSK_SURFACE_V1_COVER_EDGE_LEFT || (on && (width <= 0 || height <= 0))) {
      wl_resource_post_error(resource, DSK_SURFACE_V1_ERROR_INVALID_VALUE, "invalid content cover, edge %u", edge);
      return;
    }
    state->pendingContentCover = ContentCover{
        .edge = static_cast<ContentCover::Edge>(edge),
        .rect = {wl_fixed_to_double(x), wl_fixed_to_double(y), wl_fixed_to_double(width), wl_fixed_to_double(height)}
    };
  }

  void DskSurfaceManager::handleSetSecure(wl_client* /*client*/, wl_resource* resource, uint32_t secure) {
    Surface* state = fromResource(resource);
    if (state == nullptr) {
      return;
    }
    state->pendingSecure = secure != 0;
  }

  void DskSurfaceManager::handleSetCaptureExcluded(wl_client* client, wl_resource* resource, uint32_t excluded) {
    Surface* state = fromResource(resource);
    if (state == nullptr) {
      return;
    }
    const auto& mayExclude = state->manager->m_captureExclusionPolicy;
    if (mayExclude && mayExclude(client)) {
      state->pendingCaptureExcluded = excluded != 0;
    }
  }

  void DskSurfaceManager::handleSetBackdropProbe(wl_client* /*client*/, wl_resource* resource, uint32_t enabled) {
    Surface* state = fromResource(resource);
    if (state == nullptr) {
      return;
    }
    state->pendingProbe = enabled != 0;
  }

  void DskSurfaceManager::handleSetBackdropProbeRect(
      wl_client* /*client*/, wl_resource* resource, int32_t x, int32_t y, int32_t width, int32_t height
  ) {
    if (Surface* state = fromResource(resource)) {
      state->pendingProbeRect = width > 0 && height > 0 ? wlr_box{x, y, width, height} : wlr_box{};
    }
  }

  void DskSurfaceManager::handleAnnounceGlass(
      wl_client* /*client*/, wl_resource* resource, uint32_t role, int32_t x, int32_t y, int32_t width, int32_t height,
      wl_resource* goesOnFrom
  ) {
    if (role == DSK_SURFACE_V1_GLASS_ROLE_NONE || role > static_cast<uint32_t>(glass::kRoleCount)) {
      wl_resource_post_error(resource, DSK_SURFACE_V1_ERROR_INVALID_VALUE, "unknown glass role %u", role);
      return;
    }
    if (Surface* state = fromResource(resource); state != nullptr && width > 0 && height > 0) {
      state->pendingAnnounced = {.role = static_cast<glass::Role>(role - 1), .box = {x, y, width, height}};
      if (const Surface* from = goesOnFrom != nullptr ? fromResource(goesOnFrom) : nullptr) {
        state->pendingAnnounced->over = from->current.openedOver.value_or(0.0F);
      }
    }
  }

  void DskSurfaceManager::handleLaunchFrom(
      wl_client* client, wl_resource* resource, int32_t x, int32_t y, int32_t width, int32_t height
  ) {
    Surface* state = fromResource(resource);
    if (state == nullptr || state->surface == nullptr || width <= 0 || height <= 0
        || !state->manager->m_launchFromHandler) {
      return;
    }
    state->manager->m_launchFromHandler(client, state->surface, wlr_box{x, y, width, height});
  }

  void DskSurfaceManager::handleWindowIcon(
      wl_client* /*client*/, wl_resource* resource, const char* identifier, int32_t x, int32_t y, int32_t width,
      int32_t height
  ) {
    Surface* state = fromResource(resource);
    if (state == nullptr || state->surface == nullptr || identifier == nullptr || !state->manager->m_windowIconHandler) {
      return;
    }
    state->manager->m_windowIconHandler(state->surface, identifier, wlr_box{x, y, width, height});
  }

  void DskSurfaceManager::handleGetShape(wl_client* client, wl_resource* resource, uint32_t id) {
    Surface* state = fromResource(resource);
    wl_resource* shapeResource = wl_resource_create(client, &dsk_shape_v1_interface, wl_resource_get_version(resource), id);
    if (shapeResource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    auto* shape = new Shape{.manager = state != nullptr ? state->manager : nullptr, .resource = shapeResource, .parent = state};
    wl_resource_set_implementation(shapeResource, &kShapeImplementation, shape, handleShapeResourceDestroyed);
    if (state != nullptr) {
      shape->motion.identity = state->manager->m_nextShapeIdentity++;
      state->shapes.push_back(shape);
      state->current.shapes.push_back(&shape->motion);
    }
  }

  DskSurfaceManager::Shape* DskSurfaceManager::shapeFromResource(wl_resource* resource) {
    auto* shape = static_cast<Shape*>(wl_resource_get_user_data(resource));
    return shape != nullptr && shape->parent != nullptr ? shape : nullptr;
  }

  void DskSurfaceManager::handleShapeDestroy(wl_client* /*client*/, wl_resource* resource) {
    wl_resource_destroy(resource);
  }

  void DskSurfaceManager::handleShapeSet(
      wl_client* /*client*/, wl_resource* resource, uint32_t property, int32_t a, int32_t b, int32_t c, int32_t d
  ) {
    if (!validProperty(resource, property)) {
      wl_resource_post_error(resource, DSK_SURFACE_V1_ERROR_INVALID_VALUE, "invalid property %u", property);
      return;
    }
    if (Shape* shape = shapeFromResource(resource)) {
      shape->pending.push_back(
          {.kind = Op::Kind::Set,
           .serial = 0,
           .property = static_cast<SurfaceMotion::Property>(property),
           .curve = SurfaceMotion::Curve::None,
           .value = toValue(a, b, c, d),
           .loop = {}}
      );
    }
  }

  void DskSurfaceManager::handleShapeAnimate(
      wl_client* /*client*/, wl_resource* resource, uint32_t serial, uint32_t property, uint32_t curve, int32_t a,
      int32_t b, int32_t c, int32_t d
  ) {
    if (!validProperty(resource, property) || curve >= kCurveCount) {
      wl_resource_post_error(
          resource, DSK_SURFACE_V1_ERROR_INVALID_VALUE, "invalid property %u or curve %u", property, curve
      );
      return;
    }
    if (Shape* shape = shapeFromResource(resource)) {
      shape->pending.push_back(
          {.kind = Op::Kind::Animate,
           .serial = serial,
           .property = static_cast<SurfaceMotion::Property>(property),
           .curve = static_cast<SurfaceMotion::Curve>(curve),
           .value = toValue(a, b, c, d),
           .loop = {}}
      );
    }
  }

  void DskSurfaceManager::handleShapeLoop(
      wl_client* /*client*/, wl_resource* resource, uint32_t serial, uint32_t property, uint32_t wave,
      uint32_t periodMs, uint32_t seed, int32_t a, int32_t b, int32_t c, int32_t d
  ) {
    if (!validProperty(resource, property) || wave > DSK_SHAPE_V1_WAVE_NOISE) {
      wl_resource_post_error(
          resource, DSK_SURFACE_V1_ERROR_INVALID_VALUE, "invalid property %u or wave %u", property, wave
      );
      return;
    }
    if (Shape* shape = shapeFromResource(resource)) {
      shape->pending.push_back(
          {.kind = Op::Kind::Loop,
           .serial = serial,
           .property = static_cast<SurfaceMotion::Property>(property),
           .curve = SurfaceMotion::Curve::None,
           .value = toValue(a, b, c, d),
           .loop = {.wave = static_cast<SurfaceMotion::Wave>(wave), .periodMs = periodMs, .seed = seed}}
      );
    }
  }

  void DskSurfaceManager::handleShapeResourceDestroyed(wl_resource* resource) {
    auto* shape = static_cast<Shape*>(wl_resource_get_user_data(resource));
    if (shape == nullptr) {
      return;
    }
    if (Surface* parent = shape->parent) {
      std::erase(parent->shapes, shape);
      std::erase(parent->current.shapes, &shape->motion);
    }
    delete shape;
  }

  void DskSurfaceManager::applyOps(const std::vector<Op>& ops, SurfaceMotion& motion) {
    for (const Op& op : ops) {
      if (op.kind == Op::Kind::Set) {
        motion.set(op.property, op.value);
      } else if (op.kind == Op::Kind::Animate) {
        // Reduce motion: spatial properties jump; opacity keeps its fade.
        const bool still = appearanceSettings().reduceMotion && op.property != SurfaceMotion::Property::Opacity;
        motion.animate(op.serial, op.property, still ? SurfaceMotion::Curve::None : op.curve, op.value);
      } else if (op.kind == Op::Kind::Loop && !appearanceSettings().reduceMotion) {
        // Reduce motion: the property stays at its low value.
        motion.loop(op.serial, op.property, op.loop.wave, op.loop.periodMs, op.loop.seed, op.value);
      }
    }
  }

  void DskSurfaceManager::handleSurfaceResourceDestroyed(wl_resource* resource) {
    auto* state = static_cast<Surface*>(wl_resource_get_user_data(resource));
    if (state == nullptr) {
      return;
    }
    // Animations stop at their current value: the state goes with the protocol object.
    wlr_addon_finish(&state->addon);
    destroySurfaceState(state, true);
  }

  void DskSurfaceManager::destroySurfaceState(Surface* state, bool surfaceAlive) {
    if (state->documentTimer != nullptr) wl_event_source_remove(state->documentTimer);
    if (!state->documentRegistration.empty()) {
      state->manager->m_documentRegistrations.erase(state->documentRegistration);
    }
    if (surfaceAlive && (state->current.secure || state->current.captureExcluded)) {
      // The buffer the marks are about stays on screen until the client commits another one.
      state->manager->addTail(state->surface, state->current.secure, state->current.captureExcluded);
    } else {
      if (state->current.secure) {
        --state->manager->m_secureCount;
      }
      if (state->current.captureExcluded) {
        state->manager->releaseCaptureExclusion(state->surface);
      }
    }
    for (Tracker* tracker : state->manager->m_trackers) {
      for (TrackerConfig* config : {&tracker->pending, &tracker->current}) {
        std::erase_if(config->bindings, [state](const Binding& binding) { return binding.target == state; });
      }
    }
    for (Shape* shape : state->shapes) {
      shape->parent = nullptr;
    }
    for (const Committed& batch : state->committed) {
      for (wlr_buffer* buffer : {batch.glassMask, batch.glassMaskFront}) {
        if (buffer != nullptr) {
          wlr_buffer_unlock(buffer);
        }
      }
    }
    for (wlr_buffer* buffer :
         {state->pendingGlassMask, state->current.glassMask, state->pendingGlassMaskFront,
          state->current.glassMaskFront}) {
      if (buffer != nullptr) {
        wlr_buffer_unlock(buffer);
      }
    }
    wl_list_remove(&state->clientCommit.link);
    wl_list_remove(&state->commit.link);
    delete state;
  }

  void DskSurfaceManager::handleClientCommit(wl_listener* listener, void* /*data*/) {
    Surface* state = wl_container_of(listener, state, clientCommit);
    if (state->pendingProbe == true && wlr_layer_surface_v1_try_from_wlr_surface(state->surface) == nullptr) {
      wl_resource_post_error(
          state->resource, DSK_SURFACE_V1_ERROR_INVALID_VALUE, "set_backdrop_probe needs a layer-shell surface"
      );
      return;
    }
    // A fifo barrier or an acquire fence can hold this state for frames: its ops wait for it, so the glass and the
    // clip never run ahead of the pixels they frame.
    const uint32_t seq = state->surface->pending.seq;
    state->committed.push_back(
        {.seq = seq,
         .ops = std::exchange(state->pending, {}),
         .visibleRegion = std::exchange(state->pendingVisibleRegion, std::nullopt),
         .contentRegion = std::exchange(state->pendingContentRegion, std::nullopt),
         .probeRect = std::exchange(state->pendingProbeRect, std::nullopt),
         .announced = std::exchange(state->pendingAnnounced, std::nullopt),
         .glassMaskSet = std::exchange(state->pendingGlassMaskSet, false),
         .glassMask = std::exchange(state->pendingGlassMask, nullptr),
         .glassMaskBox = state->pendingGlassMaskBox,
         .glassMaskShape = std::exchange(state->pendingGlassMaskShape, {}),
         .glassMaskFrontSet = std::exchange(state->pendingGlassMaskFrontSet, false),
         .glassMaskFront = std::exchange(state->pendingGlassMaskFront, nullptr),
         .glassMaskOpacity = std::exchange(state->pendingGlassMaskOpacity, std::nullopt),
         .glassMaskFrost = std::exchange(state->pendingGlassMaskFrost, std::nullopt),
         .contentCover = std::exchange(state->pendingContentCover, std::nullopt)}
    );
    for (Shape* shape : state->shapes) {
      if (!shape->pending.empty()) {
        shape->committed.emplace_back(seq, std::exchange(shape->pending, {}));
      }
    }
    // Secure and left out of captures apply at once and fail safe; clearing one waits until this commit's buffer is the
    // one on screen.
    if (state->pendingSecure == true) {
      state->secureClearSeq.reset();
      setSecure(state, true);
    } else if (state->pendingSecure == false && state->current.secure) {
      state->secureClearSeq = seq;
    }
    state->pendingSecure.reset();
    if (state->pendingCaptureExcluded == true) {
      state->captureClearSeq.reset();
      setCaptureExcluded(state, true);
    } else if (state->pendingCaptureExcluded == false && state->current.captureExcluded) {
      state->captureClearSeq = seq;
    }
    state->pendingCaptureExcluded.reset();
    if (state->pendingProbe.has_value()) {
      state->current.probe = *std::exchange(state->pendingProbe, std::nullopt);
    }
  }

  void DskSurfaceManager::applyCommitted(Surface* state, Committed& batch) {
    for (const Op& op : batch.ops) {
      if (op.kind == Op::Kind::ClipFrom) {
        const auto to = state->manager->m_originLookup ? state->manager->m_originLookup(state->surface) : std::nullopt;
        if (!to) {
          continue;
        }
        const SurfaceMotion::Value clip{op.value[0] - to->first, op.value[1] - to->second, op.value[2], op.value[3]};
        dsk_surface_v1_send_clip_mapped(
            state->resource, wl_fixed_from_double(clip[0]), wl_fixed_from_double(clip[1]), wl_fixed_from_double(clip[2]),
            wl_fixed_from_double(clip[3])
        );
        state->current.motion.set(op.property, clip);
      } else if (op.kind == Op::Kind::Set) {
        state->current.motion.set(op.property, op.value);
      } else {
        // Reduce motion: spatial properties jump; opacity keeps its fade.
        const bool still = appearanceSettings().reduceMotion && op.property != SurfaceMotion::Property::Opacity;
        state->current.motion.animate(op.serial, op.property, still ? SurfaceMotion::Curve::None : op.curve, op.value);
      }
    }
    if (batch.visibleRegion) {
      state->current.visibleRegion = std::move(*batch.visibleRegion);
    }
    if (batch.contentRegion) {
      state->current.contentRegion = std::move(*batch.contentRegion);
    }
    if (batch.probeRect) {
      state->current.probeRect = batch.probeRect->width > 0 ? batch.probeRect : std::nullopt;
    }
    if (batch.announced && !state->surface->mapped) {
      state->current.announced = batch.announced;
    }
    if (batch.glassMaskSet) {
      if (state->current.glassMask != nullptr) {
        wlr_buffer_unlock(state->current.glassMask);
      }
      state->current.glassMask = std::exchange(batch.glassMask, nullptr);
      state->current.glassMaskBox = batch.glassMaskBox;
      state->current.glassMaskShape = batch.glassMaskShape;
      ++state->current.glassMaskSerial;
    }
    if (batch.glassMaskFrost) {
      state->current.glassMaskFrost = *batch.glassMaskFrost;
    }
    if (batch.glassMaskOpacity) {
      state->current.glassMaskOpacity = *batch.glassMaskOpacity;
    }
    if (batch.contentCover) {
      state->current.contentCover = *batch.contentCover;
    }
    // A front lives no longer than the mask it stands before.
    const bool masked = state->current.glassMask != nullptr;
    if (batch.glassMaskFrontSet || (!masked && state->current.glassMaskFront != nullptr)) {
      wlr_buffer* front = std::exchange(batch.glassMaskFront, nullptr);
      if (!masked && front != nullptr) {
        wlr_buffer_unlock(std::exchange(front, nullptr));
      }
      if (state->current.glassMaskFront != nullptr) {
        wlr_buffer_unlock(state->current.glassMaskFront);
      }
      state->current.glassMaskFront = front;
      ++state->current.glassMaskFrontSerial;
    }
  }

  void DskSurfaceManager::handleCommit(wl_listener* listener, void* /*data*/) {
    Surface* state = wl_container_of(listener, state, commit);
    const uint32_t current = state->surface->current.seq;
    const auto applied = [current](uint32_t seq) { return static_cast<int32_t>(current - seq) >= 0; };
    while (!state->committed.empty() && applied(state->committed.front().seq)) {
      applyCommitted(state, state->committed.front());
      state->committed.pop_front();
    }
    for (Shape* shape : state->shapes) {
      while (!shape->committed.empty() && applied(shape->committed.front().first)) {
        applyOps(shape->committed.front().second, shape->motion);
        shape->committed.pop_front();
      }
    }
    if (state->secureClearSeq && applied(*state->secureClearSeq)) {
      state->secureClearSeq.reset();
      setSecure(state, false);
    }
    if (state->captureClearSeq && applied(*state->captureClearSeq)) {
      state->captureClearSeq.reset();
      setCaptureExcluded(state, false);
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const auto nowMs = static_cast<uint32_t>(now.tv_sec * 1000 + now.tv_nsec / 1000000);
    sendEvents(*state, nowMs);
    for (Shape* shape : state->shapes) {
      sendShapeEvents(*shape, nowMs);
    }
  }

  void DskSurfaceManager::setSecure(Surface* state, bool secure) {
    if (state->current.secure == secure) {
      return;
    }
    state->current.secure = secure;
    if (secure) {
      ++state->manager->m_secureCount;
    } else {
      --state->manager->m_secureCount;
    }
    if (state->manager->m_secureHandler) {
      state->manager->m_secureHandler(state->surface, secure);
    }
  }

  void DskSurfaceManager::setCaptureExcluded(Surface* state, bool excluded) {
    if (state->current.captureExcluded == excluded) {
      return;
    }
    state->current.captureExcluded = excluded;
    if (excluded) {
      state->manager->m_captureExcluded.insert(state->surface);
    } else {
      state->manager->releaseCaptureExclusion(state->surface);
    }
    state->manager->syncMirrorExclusion();
    if (state->manager->m_captureExclusionHandler) {
      state->manager->m_captureExclusionHandler(state->surface);
    }
  }

  void DskSurfaceManager::handleAddonDestroy(wlr_addon* addon) {
    Surface* state = wl_container_of(addon, state, addon);
    wlr_addon_finish(addon);
    wl_resource_set_user_data(state->resource, nullptr);
    destroySurfaceState(state, false);
  }

} // namespace andromeda
