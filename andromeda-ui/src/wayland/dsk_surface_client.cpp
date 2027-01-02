#include "wayland/dsk_surface_client.h"

#include "core/timer_manager.h"
#include "dsk-surface-v1-client-protocol.h"
#include "platform/surface.h"
#include "render/core/glass_shape.h"
#include "render/animation/motion_service.h"
#include "wayland/surface.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>
#include <wayland-client-protocol.h>

namespace {
  wl_fixed_t fixed(double value) { return wl_fixed_from_double(value); }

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

// The memory of the glass masks. A clock whose size changes sends two a frame, and new memory costs more than what is
// written to it: what the compositor released holds the next one.
class DskSurfaceClient::MaskMemory : public std::enable_shared_from_this<MaskMemory> {
public:
  // A wl_shm ARGB8888 buffer holding `pixels`, destroyed when the compositor releases it; null when it cannot be made.
  wl_buffer* buffer(wl_shm* shm, const std::vector<std::uint32_t>& pixels, int width, int height) {
    if (shm == nullptr) {
      return nullptr;
    }
    const std::span<const std::byte> bytes = std::as_bytes(std::span(pixels));
    Block block = take(shm, bytes.size());
    if (block.pool == nullptr || !block.write(bytes)) {
      return nullptr;
    }
    wl_buffer* buffer = wl_shm_pool_create_buffer(block.pool, 0, width, height, width * 4, WL_SHM_FORMAT_ARGB8888);
    if (buffer != nullptr) {
      wl_buffer_add_listener(buffer, &kListener, new Lease{.memory = weak_from_this(), .block = std::move(block)});
    }
    return buffer;
  }

private:
  static constexpr std::size_t kSpares = 2;
  static constexpr std::chrono::milliseconds kKept{500};

  struct Block {
    Block() = default;
    Block(const Block&) = delete;
    Block& operator=(const Block&) = delete;
    Block(Block&& other) noexcept { *this = std::move(other); }
    Block& operator=(Block&& other) noexcept {
      std::swap(pool, other.pool);
      std::swap(fd, other.fd);
      std::swap(size, other.size);
      return *this;
    }
    ~Block() {
      if (pool != nullptr) {
        wl_shm_pool_destroy(pool);
      }
      if (fd >= 0) {
        close(fd);
      }
    }

    [[nodiscard]] bool write(std::span<const std::byte> bytes) const {
      std::size_t done = 0;
      while (done < bytes.size()) {
        const ssize_t n = pwrite(fd, bytes.data() + done, bytes.size() - done, static_cast<off_t>(done));
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n <= 0) {
          return false;
        }
        done += static_cast<std::size_t>(n);
      }
      return true;
    }

    wl_shm_pool* pool = nullptr;
    int fd = -1;
    std::size_t size = 0;
  };

  struct Lease {
    std::weak_ptr<MaskMemory> memory;
    Block block;
  };

  static void released(void* data, wl_buffer* buffer) {
    const std::unique_ptr<Lease> lease(static_cast<Lease*>(data));
    wl_buffer_destroy(buffer);
    if (const auto memory = lease->memory.lock()) {
      memory->keep(std::move(lease->block));
    }
  }
  static constexpr wl_buffer_listener kListener = {.release = released};

  Block take(wl_shm* shm, std::size_t size) {
    if (const auto it = std::ranges::find_if(m_spares, [size](const Block& spare) { return spare.size >= size; });
        it != m_spares.end()) {
      Block block = std::move(*it);
      m_spares.erase(it);
      return block;
    }
    Block block;
    // Room to grow: memory that is never written is never there.
    block.size = size + size / 4;
    block.fd = memfd_create("desk-glass-mask", MFD_CLOEXEC);
    if (block.fd >= 0 && ftruncate(block.fd, static_cast<off_t>(block.size)) == 0) {
      block.pool = wl_shm_create_pool(shm, block.fd, static_cast<std::int32_t>(block.size));
    }
    return block;
  }

  void keep(Block block) {
    if (m_spares.size() == kSpares) {
      m_spares.erase(m_spares.begin());
    }
    m_spares.push_back(std::move(block));
    m_rest.start(kKept, [this] { m_spares.clear(); });
  }

  std::vector<Block> m_spares;
  Timer m_rest;
};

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
    .moving = handleMoving,
    .glass_mask_ink = handleGlassMaskInk,
    .backdrop_range = handleBackdropRange,
};

DskSurfaceClient::DskSurfaceClient(dsk_surface_manager_v1* manager, wl_surface* surface)
    : m_surface(dsk_surface_manager_v1_get_surface(manager, surface)), m_wlSurface(surface),
      m_maskMemory(std::make_shared<MaskMemory>()) {
  dsk_surface_v1_add_listener(m_surface, &kListener, this);
}

DskSurfaceClient::~DskSurfaceClient() { dsk_surface_v1_destroy(m_surface); }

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
  if ((!changed && !contentCard) || dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_WATCH_FRAME_SINCE_VERSION) {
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
  if (property == Property::Clip) {
    noteClip(value[2] > 0.0 && value[3] > 0.0);
  }
  dsk_surface_v1_set(
      m_surface, static_cast<uint32_t>(property), fixed(value[0]), fixed(value[1]), fixed(value[2]), fixed(value[3])
  );
  noteUncommitted(m_wlSurface);
}

bool DskSurfaceClient::setSecure(bool secure) {
  if (wl_proxy_get_version(reinterpret_cast<wl_proxy*>(m_surface)) < DSK_SURFACE_V1_SET_SECURE_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_set_secure(m_surface, secure ? 1U : 0U);
  noteUncommitted(m_wlSurface);
  return true;
}

bool DskSurfaceClient::setCaptureExcluded(bool excluded) {
  if (dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_SET_CAPTURE_EXCLUDED_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_set_capture_excluded(m_surface, excluded ? 1U : 0U);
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

bool DskSurfaceClient::setGlassMask(wl_shm* shm, const GlassShape& shape) {
  if (dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_SET_GLASS_MASK_SINCE_VERSION) {
    return false;
  }
  if (shape.pixels.empty()) {
    dsk_surface_v1_set_glass_mask(m_surface, nullptr, 0, 0, 0, 0);
    noteUncommitted(m_wlSurface);
    return true;
  }
  wl_buffer* buffer = m_maskMemory->buffer(shm, shape.pixels, shape.pixelWidth, shape.pixelHeight);
  if (buffer == nullptr) {
    return false;
  }
  dsk_surface_v1_set_glass_mask(m_surface, buffer, shape.x, shape.y, shape.width, shape.height);
  if (shapesGlass()) {
    dsk_surface_v1_set_glass_mask_shape(m_surface, fixed(shape.spread), fixed(shape.thickness));
  }
  noteUncommitted(m_wlSurface);
  return true;
}

bool DskSurfaceClient::setGlassMaskFront(
    wl_shm* shm, std::span<const std::uint8_t> alpha, int width, int height, float scale
) {
  if (dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_SET_GLASS_MASK_FRONT_SINCE_VERSION) {
    return false;
  }
  wl_buffer* buffer = nullptr;
  if (!alpha.empty()) {
    buffer = m_maskMemory->buffer(shm, glassFront(alpha, width, height, scale), width, height);
    if (buffer == nullptr) {
      return false;
    }
  }
  dsk_surface_v1_set_glass_mask_front(m_surface, buffer);
  noteUncommitted(m_wlSurface);
  return true;
}

bool DskSurfaceClient::setGlassMaskOpacity(float opacity) {
  if (dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_SET_GLASS_MASK_OPACITY_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_set_glass_mask_opacity(m_surface, wl_fixed_from_double(opacity));
  noteUncommitted(m_wlSurface);
  return true;
}

bool DskSurfaceClient::setGlassMaskFrost(float frost) {
  if (dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_SET_GLASS_MASK_FROST_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_set_glass_mask_frost(m_surface, wl_fixed_from_double(frost));
  noteUncommitted(m_wlSurface);
  return true;
}

bool DskSurfaceClient::fadeOutOnUnlock() {
  if (dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_FADE_OUT_ON_UNLOCK_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_fade_out_on_unlock(m_surface);
  return true;
}

bool DskSurfaceClient::shapesGlass() const noexcept {
  return dsk_surface_v1_get_version(m_surface) >= DSK_SURFACE_V1_SET_GLASS_MASK_SHAPE_SINCE_VERSION;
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

bool DskSurfaceClient::setContentCover(CoverEdge edge, const Value& rect) {
  if (dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_SET_CONTENT_COVER_SINCE_VERSION) {
    return false;
  }
  dsk_surface_v1_set_content_cover(
      m_surface, static_cast<std::uint32_t>(edge), fixed(rect[0]), fixed(rect[1]), fixed(rect[2]), fixed(rect[3])
  );
  noteUncommitted(m_wlSurface);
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

void DskSurfaceClient::handleBackdropRange(
    void* data, dsk_surface_v1* /*surface*/, int32_t darkest, int32_t brightest
) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  if (self->m_backdropProbe && self->m_onBackdropRange) {
    self->m_onBackdropRange(
        static_cast<float>(wl_fixed_to_double(darkest)), static_cast<float>(wl_fixed_to_double(brightest))
    );
  }
}

void DskSurfaceClient::handleShapeLuminance(
    void* /*data*/, dsk_surface_v1* /*surface*/, dsk_shape_v1* /*shape*/, int32_t /*mean*/, int32_t /*darkest*/,
    int32_t /*brightest*/
) {}

void DskSurfaceClient::handleInk(
    void* data, dsk_surface_v1* /*surface*/, dsk_shape_v1* shape, uint32_t ink, uint32_t animate
) {
  const glass::Ink value = ink == DSK_SURFACE_V1_GLASS_INK_BLACK ? glass::Ink::Black : glass::Ink::White;
  auto* self = static_cast<DskSurfaceClient*>(data);
  auto* client = shape != nullptr ? static_cast<DskShapeClient*>(dsk_shape_v1_get_user_data(shape)) : nullptr;
  if (shape == nullptr) {
    self->m_ink = value;
  }
  if (const auto& callback = client != nullptr ? client->m_onInk : self->m_onInk) {
    callback(value, animate != 0);
  }
}

void DskSurfaceClient::handleGlassMaskInk(void* data, dsk_surface_v1* /*surface*/, uint32_t ink, uint32_t animate) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  if (self->m_onGlassMaskInk) {
    self->m_onGlassMaskInk(ink == DSK_SURFACE_V1_GLASS_INK_BLACK ? glass::Ink::Black : glass::Ink::White, animate != 0);
  }
}

void DskSurfaceClient::setOnInk(std::function<void(glass::Ink ink, bool animate)> callback) {
  m_onInk = std::move(callback);
  if (m_onInk && m_ink) {
    m_onInk(*m_ink, false);
  }
}

void DskSurfaceClient::announceGlass(glass::Role role, const InputRect& rect, const DskSurfaceClient* goesOnFrom) {
  if (!glass::choosesAtOpen(role) || rect.width <= 0 || rect.height <= 0
      || dsk_surface_v1_get_version(m_surface) < DSK_SURFACE_V1_ANNOUNCE_GLASS_SINCE_VERSION) {
    return;
  }
  dsk_surface_v1_announce_glass(
      m_surface, static_cast<std::uint32_t>(role) + 1U, rect.x, rect.y, rect.width, rect.height,
      goesOnFrom != nullptr ? goesOnFrom->m_surface : nullptr
  );
  noteUncommitted(m_wlSurface);
}

void DskSurfaceClient::handlePresence(void* data, dsk_surface_v1* /*surface*/, uint32_t presence) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  if (self->m_onPresence) {
    self->m_onPresence(presence);
  }
}

void DskSurfaceClient::handleMoving(void* data, dsk_surface_v1* /*surface*/, uint32_t moving) {
  auto* self = static_cast<DskSurfaceClient*>(data);
  if (self->m_onMoving) {
    self->m_onMoving(moving != 0);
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

DskShapeClient::~DskShapeClient() { dsk_shape_v1_destroy(m_shape); }

void DskShapeClient::set(Property property, const Value& value) {
  dsk_shape_v1_set(
      m_shape, static_cast<uint32_t>(property), fixed(value[0]), fixed(value[1]), fixed(value[2]), fixed(value[3])
  );
  noteUncommitted(m_wlSurface);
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

void DskShapeClient::animate(
    Property property, Curve curve, const Value& to, DskSurfaceClient::DoneCallback onDone,
    DskSurfaceClient::StartedCallback onStarted
) {
  // Rulebook 7.8, as DskSurfaceClient::animate.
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
  curve = DskSurfaceClient::compatCurve(curve, dsk_shape_v1_get_version(m_shape));
  dsk_shape_v1_animate(
      m_shape, serial, static_cast<uint32_t>(property), static_cast<uint32_t>(curve), fixed(to[0]), fixed(to[1]),
      fixed(to[2]), fixed(to[3])
  );
  noteUncommittedCommand(m_wlSurface);
}

void DskShapeClient::handleStarted(void* data, dsk_shape_v1* /*shape*/, uint32_t serial, uint32_t time) {
  auto* self = static_cast<DskShapeClient*>(data);
  if (auto started = self->m_started.extract(serial)) {
    started.mapped()(time);
  }
}

void DskShapeClient::handleDone(void* data, dsk_shape_v1* /*shape*/, uint32_t serial, uint32_t reason) {
  auto* self = static_cast<DskShapeClient*>(data);
  self->m_started.erase(serial);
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
