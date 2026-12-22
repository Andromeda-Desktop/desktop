#include "wayland/dsk_surface_client.h"

#include "dsk-surface-v1-client-protocol.h"
#include "platform/surface.h"
#include "render/animation/motion_service.h"
#include "wayland/surface.h"

#include <cstring>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>
#include <wayland-client-protocol.h>

namespace {
  wl_fixed_t fixed(double value) { return wl_fixed_from_double(value); }

  template <typename Target>
  void updateAdaptiveTint(
      Target& target, DskSurfaceClient::AdaptiveTint& sent, glass::Tone tone, const DskSurfaceClient::Value& value
  ) {
    const auto next = std::pair{tone, value};
    if (sent == next) {
      return;
    }
    using Property = DskSurfaceClient::Property;
    const auto& motion = MotionService::instance();
    // A tone flip crosses from the old tint on the ink's spring (spring.adapt, LiquidAppearance::apply), so glass and
    // labels turn together.
    if (sent && sent->first != tone && motion.enabled() && !motion.reduced() && value[3] < 1.0) {
      target.animate(Property::Tint, DskSurfaceClient::Curve::SpringAdapt, value);
    } else {
      target.set(Property::Tint, value);
    }
    sent = next;
  }

  template <typename Target>
  void stageAdaptiveTint(Target& target, DskSurfaceClient::AdaptiveTint& sent, wl_surface* surface,
                         glass::Tone tone, const DskSurfaceClient::Value& value) {
    if (auto* owner = WaylandSurface::fromWl(surface); owner != nullptr) {
      if (sent == std::pair{tone, value}) {
        owner->stageGlassTint(&target, {});
      } else {
        owner->stageGlassTint(&target, [&target, &sent, tone, value] { updateAdaptiveTint(target, sent, tone, value); });
      }
    } else {
      updateAdaptiveTint(target, sent, tone, value);
    }
  }

  void cancelAdaptiveTint(wl_surface* surface, const void* target) {
    if (auto* owner = WaylandSurface::fromWl(surface); owner != nullptr) {
      owner->stageGlassTint(target, {});
    }
  }

  void noteUncommitted(wl_surface* surface) {
    if (WaylandSurface* owner = WaylandSurface::fromWl(surface); owner != nullptr) {
      owner->noteUncommittedState();
    }
  }

  void noteUncommittedCommand(wl_surface* surface) {
    if (WaylandSurface* owner = WaylandSurface::fromWl(surface); owner != nullptr) {
      owner->noteUncommittedCommand();
    }
  }
} // namespace

const dsk_surface_v1_listener DskSurfaceClient::kListener = {
    .started = handleStarted,
    .done = handleDone,
    .clip_mapped = handleClipMapped,
    .backdrop = handleBackdrop,
    .density = handleDensity,
    .presence = handlePresence,
    .backdrop_luminance = handleBackdropLuminance,
    .shape_luminance = handleShapeLuminance,
    .frame_radius = handleFrameRadius,
    .document_receiver = handleDocumentReceiver,
    .document_offer = handleDocumentOffer,
    .document_observer = handleDocumentObserver,
    .document_placement = handleDocumentPlacement,
    .ink = handleInk,
};

DskSurfaceClient::DskSurfaceClient(dsk_surface_manager_v1* manager, wl_surface* surface)
    : m_surface(dsk_surface_manager_v1_get_surface(manager, surface)), m_wlSurface(surface) {
  dsk_surface_v1_add_listener(m_surface, &kListener, this);
}

DskSurfaceClient::~DskSurfaceClient() {
  cancelAdaptiveTint(m_wlSurface, this);
  dsk_surface_v1_destroy(m_surface);
}

bool DskSurfaceClient::requestAttention() {
  if (dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_REQUEST_ATTENTION_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_request_attention(m_surface);
  return true;
}

bool DskSurfaceClient::registerDocumentReceiver(std::function<void(std::string)> reply) {
  if (!reply || m_documentRegistration
      || dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_REGISTER_DOCUMENT_RECEIVER_SINCE_VERSION) return false;
  m_documentRegistration = std::move(reply);
  dsk_surface_v1_register_document_receiver(m_surface);
  return true;
}

void DskSurfaceClient::handleDocumentReceiver(void* data, dsk_surface_v1*, const char* registration) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  auto reply = std::exchange(self->m_documentRegistration, {});
  if (reply) reply(registration != nullptr ? registration : "");
}

bool DskSurfaceClient::supportsDocumentOpen() const noexcept {
  return dsk_surface_v1_get_version(m_surface) >= DSK_SURFACE_V1_OFFER_DOCUMENT_OPEN_SINCE_VERSION;
}

bool DskSurfaceClient::offerDocumentOpen(
    const std::string& token, const std::string& registration, std::function<void(DocumentOffer)> reply
) {
  if (!reply || token.empty() || registration.empty() || m_documentOffer
      || dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_OFFER_DOCUMENT_OPEN_SINCE_VERSION) return false;
  m_documentOffer = std::move(reply);
  dsk_surface_v1_offer_document_open(m_surface, token.c_str(), registration.c_str());
  return true;
}

bool DskSurfaceClient::observeDocumentOpen(
    const std::string& token, std::function<void(bool)> armed, std::function<void(bool)> reply
) {
  if (!armed || !reply || token.empty() || m_documentArmed || m_documentPlacement
      || dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_OBSERVE_DOCUMENT_OPEN_SINCE_VERSION) return false;
  m_documentArmed = std::move(armed);
  m_documentPlacement = std::move(reply);
  dsk_surface_v1_observe_document_open(m_surface, token.c_str());
  return true;
}

void DskSurfaceClient::handleDocumentOffer(void* data, dsk_surface_v1*, uint32_t status) {
  auto reply = std::exchange(static_cast<DskSurfaceClient*>(data)->m_documentOffer, {});
  if (reply) reply(status == 2 ? DocumentOffer::GuardedFresh : DocumentOffer::Rejected);
}

void DskSurfaceClient::handleDocumentObserver(void* data, dsk_surface_v1*, uint32_t armed) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  auto reply = std::exchange(self->m_documentArmed, {});
  if (armed != 1) self->m_documentPlacement = {};
  if (reply) reply(armed == 1);
}

void DskSurfaceClient::handleDocumentPlacement(void* data, dsk_surface_v1*, uint32_t accepted) {
  auto reply = std::exchange(static_cast<DskSurfaceClient*>(data)->m_documentPlacement, {});
  if (reply) reply(accepted == 1);
}

void DskSurfaceClient::watchFrame(bool contentCard, std::function<void(int)> changed) {
  if (!changed || dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_WATCH_FRAME_SINCE_VERSION) {
    return;
  }
  m_frameChanged = std::move(changed);
  dsk_surface_v1_watch_frame(m_surface, contentCard ? 1U : 0U);
}

void DskSurfaceClient::handleFrameRadius(void* data, dsk_surface_v1*, uint32_t radius) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  if (self->m_frameChanged) {
    self->m_frameChanged(static_cast<int>(radius));
  }
}

void DskSurfaceClient::setElevation(Elevation level) {
  dsk_surface_v1_set_elevation(m_surface, static_cast<uint32_t>(level));
  noteUncommitted(m_wlSurface);
}

void DskSurfaceClient::noteClip(bool set) {
  if (set != m_hasClip) {
    m_hasClip = set;
    if (m_onHasClip) {
      m_onHasClip();
    }
  }
}

void DskSurfaceClient::set(Property property, const Value& value) {
  if (property == Property::Tint) {
    cancelAdaptiveTint(m_wlSurface, this);
    m_adaptiveTint.reset();
  }
  if (property == Property::Clip) {
    noteClip(value[2] > 0.0 && value[3] > 0.0);
  }
  dsk_surface_v1_set(
      m_surface, static_cast<uint32_t>(property), fixed(value[0]), fixed(value[1]), fixed(value[2]), fixed(value[3])
  );
  noteUncommitted(m_wlSurface);
}

void DskSurfaceClient::setAdaptiveTint(glass::Tone tone, const Value& value) {
  stageAdaptiveTint(*this, m_adaptiveTint, m_wlSurface, tone, value);
}

bool DskSurfaceClient::setSecure(bool secure) {
  if (wl_proxy_get_version(reinterpret_cast<wl_proxy*>(m_surface)) < DSK_SURFACE_V1_SET_SECURE_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_set_secure(m_surface, secure ? 1U : 0U);
  noteUncommitted(m_wlSurface);
  return true;
}

bool DskSurfaceClient::setBackdropProbe(bool enabled) {
  if (wl_proxy_get_version(reinterpret_cast<wl_proxy*>(m_surface)) < DSK_SURFACE_V1_SET_BACKDROP_PROBE_SINCE_VERSION) {
    return false;
  }
  if (m_backdropProbe != enabled) {
    m_backdropProbe = enabled;
    dsk_surface_v1_set_backdrop_probe(m_surface, enabled ? 1U : 0U);
    noteUncommitted(m_wlSurface);
  }
  return true;
}

bool DskSurfaceClient::hasShapeLuminance() const {
  return dsk_surface_v1_get_version(m_surface) >= DSK_SURFACE_V1_SHAPE_LUMINANCE_SINCE_VERSION;
}

bool DskSurfaceClient::setBackdropProbeRect(const InputRect& rect) {
  if (dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_SET_BACKDROP_PROBE_RECT_SINCE_VERSION) {
    return false;
  }
  const std::array values{rect.x, rect.y, rect.width, rect.height};
  if (m_backdropProbeRect != values) {
    m_backdropProbeRect = values;
    dsk_surface_v1_set_backdrop_probe_rect(m_surface, rect.x, rect.y, rect.width, rect.height);
    noteUncommitted(m_wlSurface);
  }
  return true;
}

bool DskSurfaceClient::setVisibleRegion(wl_region* region) {
  if (wl_proxy_get_version(reinterpret_cast<wl_proxy*>(m_surface)) < DSK_SURFACE_V1_SET_VISIBLE_REGION_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_set_visible_region(m_surface, region);
  noteUncommitted(m_wlSurface);
  return true;
}

bool DskSurfaceClient::setContentRegion(wl_region* region) {
  if (wl_proxy_get_version(reinterpret_cast<wl_proxy*>(m_surface)) < DSK_SURFACE_V1_SET_CONTENT_REGION_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_set_content_region(m_surface, region);
  noteUncommitted(m_wlSurface);
  return true;
}

bool DskSurfaceClient::setContentRegion(wl_compositor* compositor, const std::vector<InputRect>& rects) {
  wl_region* region = wl_compositor_create_region(compositor);
  for (const auto& r : rects) {
    wl_region_add(region, r.x, r.y, r.width, r.height);
  }
  const bool sent = setContentRegion(region);
  wl_region_destroy(region);
  return sent;
}

namespace {
  // A mask buffer lives until the compositor releases it (when the next mask replaces it).
  const wl_buffer_listener kMaskBufferListener = {
      .release = [](void* /*data*/, wl_buffer* buffer) { wl_buffer_destroy(buffer); },
  };
} // namespace

bool DskSurfaceClient::setGlassMask(
    wl_shm* shm, const std::vector<std::uint8_t>& alpha, int pixelWidth, int pixelHeight, int x, int y, int width,
    int height
) {
  if (wl_proxy_get_version(reinterpret_cast<wl_proxy*>(m_surface)) < DSK_SURFACE_V1_SET_GLASS_MASK_SINCE_VERSION) {
    return false;
  }
  if (alpha.empty() || pixelWidth <= 0 || pixelHeight <= 0
      || alpha.size() < static_cast<std::size_t>(pixelWidth) * static_cast<std::size_t>(pixelHeight)) {
    dsk_surface_v1_set_glass_mask(m_surface, nullptr, 0, 0, 0, 0);
    noteUncommitted(m_wlSurface);
    return true;
  }
  if (shm == nullptr) {
    return false;
  }
  const int stride = pixelWidth * 4;
  const std::size_t size = static_cast<std::size_t>(stride) * static_cast<std::size_t>(pixelHeight);
  const int fd = memfd_create("desk-glass-mask", MFD_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
    close(fd);
    return false;
  }
  void* map = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (map == MAP_FAILED) {
    close(fd);
    return false;
  }
  // ARGB8888 premultiplied white: only the alpha matters to the compositor's stencil.
  auto* pixels = static_cast<std::uint32_t*>(map);
  for (std::size_t i = 0; i < static_cast<std::size_t>(pixelWidth) * static_cast<std::size_t>(pixelHeight); ++i) {
    const std::uint32_t a = alpha[i];
    pixels[i] = (a << 24U) | (a << 16U) | (a << 8U) | a;
  }
  munmap(map, size);
  wl_shm_pool* pool = wl_shm_create_pool(shm, fd, static_cast<std::int32_t>(size));
  close(fd);
  wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, pixelWidth, pixelHeight, stride, WL_SHM_FORMAT_ARGB8888);
  wl_shm_pool_destroy(pool);
  if (buffer == nullptr) {
    return false;
  }
  wl_buffer_add_listener(buffer, &kMaskBufferListener, nullptr);
  dsk_surface_v1_set_glass_mask(m_surface, buffer, x, y, width, height);
  noteUncommitted(m_wlSurface);
  return true;
}

bool DskSurfaceClient::windowIcon(const std::string& identifier, int x, int y, int width, int height) {
  if (wl_proxy_get_version(reinterpret_cast<wl_proxy*>(m_surface)) < DSK_SURFACE_V1_WINDOW_ICON_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_window_icon(m_surface, identifier.c_str(), x, y, width, height);
  return true;
}

bool DskSurfaceClient::launchFrom(int x, int y, int width, int height) {
  if (wl_proxy_get_version(reinterpret_cast<wl_proxy*>(m_surface)) < DSK_SURFACE_V1_LAUNCH_FROM_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_launch_from(m_surface, x, y, width, height);
  return true;
}

bool DskSurfaceClient::setClipFrom(wl_surface* source, const Value& rect) {
  if (wl_proxy_get_version(reinterpret_cast<wl_proxy*>(m_surface)) < DSK_SURFACE_V1_SET_CLIP_FROM_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_set_clip_from(m_surface, source, fixed(rect[0]), fixed(rect[1]), fixed(rect[2]), fixed(rect[3]));
  noteUncommitted(m_wlSurface);
  noteClip(true);
  return true;
}

DskSurfaceClient::Curve DskSurfaceClient::compatCurve(Curve curve, uint32_t version) {
  if (curve == Curve::SpringAdapt && version < 30) {
    curve = Curve::SpringEffects;
  }
  if (version >= 3 || static_cast<uint32_t>(curve) < static_cast<uint32_t>(Curve::SpringOpen)) {
    return curve;
  }
  switch (curve) {
  case Curve::SpringClose:
  case Curve::SpringPress:
  case Curve::SpringEffectsFast:
    return Curve::SpringSnappy;
  case Curve::SpringOpen:
  case Curve::SpringIslandExpand:
  case Curve::SpringRelease:
    return Curve::SpringBouncy;
  default:
    return Curve::SpringStandard;
  }
}

bool DskSurfaceClient::hasElevationProperty() const {
  return dsk_surface_v1_get_version(m_surface) >= 4;
}

bool DskSurfaceClient::hasLiquidProperty() const { return dsk_surface_v1_get_version(m_surface) >= 5; }

bool DskSurfaceClient::hasBlurProperty() const { return dsk_surface_v1_get_version(m_surface) >= 15; }

bool DskSurfaceClient::hasSoloProperty() const { return dsk_surface_v1_get_version(m_surface) >= 18; }

bool DskSurfaceClient::hasRotationProperty() const { return dsk_surface_v1_get_version(m_surface) >= 22; }

bool DskSurfaceClient::hasCornersProperty() const { return dsk_surface_v1_get_version(m_surface) >= 23; }
bool DskSurfaceClient::hasGlassProperty() const { return dsk_surface_v1_get_version(m_surface) >= 24; }
bool DskSurfaceClient::hasSoftRimProperty() const { return dsk_surface_v1_get_version(m_surface) >= 26; }

bool DskSurfaceClient::hasGlassRoles() const { return dsk_surface_v1_get_version(m_surface) >= 32; }

bool DskSurfaceClient::hasPopupGlassMotion() const { return dsk_surface_v1_get_version(m_surface) >= 27; }

bool DskSurfaceClient::hasStrokeProperty() const { return dsk_surface_v1_get_version(m_surface) >= 7; }

bool DskSurfaceClient::hasTintProperty() const { return dsk_surface_v1_get_version(m_surface) >= 9; }

bool DskSurfaceClient::hasShapes() const { return dsk_surface_v1_get_version(m_surface) >= 10; }

bool DskSurfaceClient::managerHasTint(dsk_surface_manager_v1* manager) {
  return manager != nullptr && dsk_surface_manager_v1_get_version(manager) >= 9;
}

bool DskSurfaceClient::managerHasGlassRoles(dsk_surface_manager_v1* manager) {
  return manager != nullptr && dsk_surface_manager_v1_get_version(manager) >= 32;
}

DskSurfaceClient::Curve DskSurfaceClient::effectiveCurve(Curve curve) const {
  return compatCurve(curve, dsk_surface_v1_get_version(m_surface));
}

void DskSurfaceClient::animate(
    Property property, Curve curve, const Value& to, DoneCallback onDone, StartedCallback onStarted
) {
  if (property == Property::Tint) {
    cancelAdaptiveTint(m_wlSurface, this);
    m_adaptiveTint.reset();
  }
  // Rulebook 7.8: animations off make every change instant; reduced motion keeps only the opacity crossfade.
  const auto& motion = MotionService::instance();
  if (!motion.enabled() || (motion.reduced() && property != Property::Opacity)) {
    curve = Curve::None;
  }
  const uint32_t serial = m_nextSerial++;
  if (onDone) {
    m_pending.emplace(serial, std::move(onDone));
  }
  if (onStarted) {
    m_started.emplace(serial, std::move(onStarted));
  }
  if (property == Property::Clip) {
    noteClip(to[2] > 0.0 && to[3] > 0.0);
  }
  dsk_surface_v1_animate(
      m_surface, serial, static_cast<uint32_t>(property),
      static_cast<uint32_t>(effectiveCurve(curve)), fixed(to[0]), fixed(to[1]), fixed(to[2]), fixed(to[3])
  );
  noteUncommittedCommand(m_wlSurface);
}

void DskSurfaceClient::handleStarted(void* data, dsk_surface_v1* /*surface*/, uint32_t serial, uint32_t time) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  const auto it = self->m_started.find(serial);
  if (it == self->m_started.end()) {
    return;
  }
  StartedCallback callback = std::move(it->second);
  self->m_started.erase(it);
  callback(time);
}

void DskSurfaceClient::handleClipMapped(
    void* data, dsk_surface_v1* /*surface*/, int32_t x, int32_t y, int32_t width, int32_t height
) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  self->m_mappedClip =
      Value{wl_fixed_to_double(x), wl_fixed_to_double(y), wl_fixed_to_double(width), wl_fixed_to_double(height)};
  if (self->m_onClipMapped) {
    self->m_onClipMapped(*self->m_mappedClip);
  }
}

void DskSurfaceClient::handleBackdrop(void* /*data*/, dsk_surface_v1* /*surface*/, uint32_t /*tone*/) {}

void DskSurfaceClient::handleDensity(void* data, dsk_surface_v1* /*surface*/, int32_t density) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  self->m_density = static_cast<float>(wl_fixed_to_double(density));
  if (self->m_onDensity) {
    self->m_onDensity(self->m_density);
  }
}

void DskSurfaceClient::handleBackdropLuminance(void* data, dsk_surface_v1* /*surface*/, int32_t luminance) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  if (self->m_backdropProbe && self->m_onLuminance) {
    self->m_onLuminance(static_cast<float>(wl_fixed_to_double(luminance)));
  }
}

void DskSurfaceClient::handleShapeLuminance(
    void* data, dsk_surface_v1* /*surface*/, dsk_shape_v1* shape, int32_t mean, int32_t darkest, int32_t brightest
) {
  if (shape == nullptr || !static_cast<DskSurfaceClient*>(data)->m_backdropProbe) {
    return;
  }
  auto* client = static_cast<DskShapeClient*>(dsk_shape_v1_get_user_data(shape));
  if (client != nullptr && client->m_onLuminance) {
    client->m_onLuminance({
        static_cast<float>(wl_fixed_to_double(mean)), static_cast<float>(wl_fixed_to_double(darkest)),
        static_cast<float>(wl_fixed_to_double(brightest)),
    });
  }
}

void DskSurfaceClient::handleInk(
    void* data, dsk_surface_v1* /*surface*/, dsk_shape_v1* shape, uint32_t ink, uint32_t animate
) {
  const glass::Ink value = ink == DSK_SURFACE_V1_GLASS_INK_BLACK ? glass::Ink::Black : glass::Ink::White;
  auto* self = static_cast<DskSurfaceClient*>(data);
  auto* client = shape != nullptr ? static_cast<DskShapeClient*>(dsk_shape_v1_get_user_data(shape)) : nullptr;
  if (const auto& callback = client != nullptr ? client->m_onInk : self->m_onInk) {
    callback(value, animate != 0);
  }
}

void DskSurfaceClient::handlePresence(void* data, dsk_surface_v1* /*surface*/, uint32_t presence) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  if (self->m_onPresence) {
    self->m_onPresence(presence);
  }
}

void DskSurfaceClient::handleDone(void* data, dsk_surface_v1* /*surface*/, uint32_t serial, uint32_t reason) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  self->m_started.erase(serial);
  const auto it = self->m_pending.find(serial);
  if (it == self->m_pending.end()) {
    return;
  }
  DoneCallback callback = std::move(it->second);
  self->m_pending.erase(it);
  callback(static_cast<EndReason>(reason));
}

const dsk_shape_v1_listener DskShapeClient::kListener = {
    .started = handleStarted,
    .done = handleDone,
};

DskShapeClient::DskShapeClient(const DskSurfaceClient& surface)
    : m_shape(dsk_surface_v1_get_shape(surface.resource())), m_wlSurface(surface.surface()) {
  dsk_shape_v1_add_listener(m_shape, &kListener, this);
}

DskShapeClient::~DskShapeClient() {
  cancelAdaptiveTint(m_wlSurface, this);
  dsk_shape_v1_destroy(m_shape);
}

void DskShapeClient::set(Property property, const Value& value) {
  if (property == Property::Tint) {
    cancelAdaptiveTint(m_wlSurface, this);
    m_adaptiveTint.reset();
  }
  dsk_shape_v1_set(
      m_shape, static_cast<uint32_t>(property), fixed(value[0]), fixed(value[1]), fixed(value[2]), fixed(value[3])
  );
  noteUncommitted(m_wlSurface);
}

void DskShapeClient::setAdaptiveTint(glass::Tone tone, const Value& value) {
  stageAdaptiveTint(*this, m_adaptiveTint, m_wlSurface, tone, value);
}

bool DskShapeClient::loop(Property property, Wave wave, uint32_t periodMs, uint32_t seed, const Value& high) {
  const auto& motion = MotionService::instance();
  if (m_shape == nullptr
      || wl_proxy_get_version(reinterpret_cast<wl_proxy*>(m_shape)) < DSK_SHAPE_V1_LOOP_SINCE_VERSION
      || !motion.enabled() || motion.reduced()) {
    return false;
  }
  dsk_shape_v1_loop(
      m_shape, m_nextSerial++, static_cast<uint32_t>(property), static_cast<uint32_t>(wave), periodMs, seed,
      fixed(high[0]), fixed(high[1]), fixed(high[2]), fixed(high[3])
  );
  noteUncommittedCommand(m_wlSurface);
  return true;
}

void DskShapeClient::animate(Property property, Curve curve, const Value& to, DskSurfaceClient::DoneCallback onDone) {
  if (property == Property::Tint) {
    cancelAdaptiveTint(m_wlSurface, this);
    m_adaptiveTint.reset();
  }
  // Rulebook 7.8, as DskSurfaceClient::animate.
  const auto& motion = MotionService::instance();
  if (!motion.enabled() || (motion.reduced() && property != Property::Opacity)) {
    curve = Curve::None;
  }
  const uint32_t serial = m_nextSerial++;
  if (onDone) {
    m_pending.emplace(serial, std::move(onDone));
  }
  curve = DskSurfaceClient::compatCurve(curve, dsk_shape_v1_get_version(m_shape));
  dsk_shape_v1_animate(
      m_shape, serial, static_cast<uint32_t>(property), static_cast<uint32_t>(curve), fixed(to[0]), fixed(to[1]),
      fixed(to[2]), fixed(to[3])
  );
  noteUncommittedCommand(m_wlSurface);
}

void DskShapeClient::handleStarted(void* /*data*/, dsk_shape_v1* /*shape*/, uint32_t /*serial*/, uint32_t /*time*/) {}

void DskShapeClient::handleDone(void* data, dsk_shape_v1* /*shape*/, uint32_t serial, uint32_t reason) {
  auto* self = static_cast<DskShapeClient*>(data);
  const auto it = self->m_pending.find(serial);
  if (it == self->m_pending.end()) {
    return;
  }
  DskSurfaceClient::DoneCallback callback = std::move(it->second);
  self->m_pending.erase(it);
  callback(static_cast<DskSurfaceClient::EndReason>(reason));
}

const dsk_tracker_v1_listener DskTrackerClient::kListener = {
    .interacting = handleInteracting,
    .inertia = handleInertia,
    .idle = handleIdle,
    .position = handlePosition,
};

DskTrackerClient::DskTrackerClient(dsk_surface_manager_v1* manager, wl_surface* surface, Callbacks callbacks)
    : m_tracker(dsk_surface_manager_v1_get_tracker(manager, surface)), m_wlSurface(surface),
      m_callbacks(std::move(callbacks)) {
  dsk_tracker_v1_add_listener(m_tracker, &kListener, this);
}

DskTrackerClient::~DskTrackerClient() { dsk_tracker_v1_destroy(m_tracker); }

void DskTrackerClient::setSource(Axis axis, uint32_t fingers, wl_region* region) {
  dsk_tracker_v1_set_source(m_tracker, static_cast<uint32_t>(axis), fingers, region);
  noteUncommitted(m_wlSurface);
}

void DskTrackerClient::setRange(double minimum, double maximum) {
  dsk_tracker_v1_set_range(m_tracker, fixed(minimum), fixed(maximum));
  noteUncommitted(m_wlSurface);
}

void DskTrackerClient::addSnap(double position) {
  dsk_tracker_v1_add_snap(m_tracker, fixed(position));
  noteUncommitted(m_wlSurface);
}

void DskTrackerClient::bind(
    DskSurfaceClient& target, DskSurfaceClient::Property property, uint32_t component, double p0, double p1,
    double v0, double v1
) {
  if (property == DskSurfaceClient::Property::Clip) {
    target.noteClip(true);
  }
  dsk_tracker_v1_bind(
      m_tracker, target.resource(), static_cast<uint32_t>(property), component, fixed(p0), fixed(p1), fixed(v0),
      fixed(v1)
  );
  noteUncommitted(m_wlSurface);
}

void DskTrackerClient::moveTo(double position, DskSurfaceClient::Curve curve) {
  dsk_tracker_v1_move_to(m_tracker, fixed(position),
      static_cast<uint32_t>(DskSurfaceClient::compatCurve(curve, dsk_tracker_v1_get_version(m_tracker))));
  noteUncommittedCommand(m_wlSurface);
}

void DskTrackerClient::watch(bool enabled) {
  dsk_tracker_v1_watch(m_tracker, enabled ? 1U : 0U);
  noteUncommitted(m_wlSurface);
}

void DskTrackerClient::handleInteracting(void* data, dsk_tracker_v1* /*tracker*/, uint32_t /*time*/) {
  if (const auto& callback = static_cast<DskTrackerClient*>(data)->m_callbacks.interacting) {
    callback();
  }
}

void DskTrackerClient::handleInertia(void* data, dsk_tracker_v1* /*tracker*/, uint32_t /*time*/, int32_t target) {
  if (const auto& callback = static_cast<DskTrackerClient*>(data)->m_callbacks.inertia) {
    callback(wl_fixed_to_double(target));
  }
}

void DskTrackerClient::handleIdle(void* data, dsk_tracker_v1* /*tracker*/, int32_t position) {
  if (const auto& callback = static_cast<DskTrackerClient*>(data)->m_callbacks.idle) {
    callback(wl_fixed_to_double(position));
  }
}

void DskTrackerClient::handlePosition(void* data, dsk_tracker_v1* /*tracker*/, uint32_t /*time*/, int32_t position) {
  if (const auto& callback = static_cast<DskTrackerClient*>(data)->m_callbacks.position) {
    callback(wl_fixed_to_double(position));
  }
}
