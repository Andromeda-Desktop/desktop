#include "wayland/surface.h"

#include "core/log.h"
#include "core/ui_phase.h"
#include "ext-background-effect-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "single-pixel-buffer-v1-client-protocol.h"
#include "ui/style.h"
#include "viewporter-client-protocol.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/frame_stats.h"
#include "wayland/glass_surface.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_egl_window.h"

#include <algorithm>
#include <array>
#include <optional>
#include <variant>
#include <format>
#include <limits>
#include <string>
#include <unordered_map>

struct WaylandSurface::CardShape {
  std::unique_ptr<DskShapeClient> client;
  std::array<std::optional<DskSurfaceClient::Value>, DskSurfaceClient::kPropertyCount> sent{};
  glass::Role role = glass::Role::Panel;
  GlassInk ink;
  Node* inkRoot = nullptr;

  void set(DskSurfaceClient::Property property, const DskSurfaceClient::Value& value);
  void hide();
};

namespace {

  constexpr Logger kLog("surface");

  std::unordered_map<const wl_surface*, WaylandSurface*>& liveSurfaces() {
    static std::unordered_map<const wl_surface*, WaylandSurface*> surfaces;
    return surfaces;
  }

  const wl_callback_listener kFrameListener = {
      .done = &WaylandSurface::handleFrameDone,
  };

  void surfaceEnter(void* data, wl_surface* surface, wl_output* output) {
    static_cast<WaylandSurface*>(data)->onSurfaceOutputEnter(surface, output);
  }

  void surfaceLeave(void* data, wl_surface* surface, wl_output* output) {
    static_cast<WaylandSurface*>(data)->onSurfaceOutputLeave(surface, output);
  }

  const wl_surface_listener kSurfaceListener = {
      .enter = surfaceEnter,
      .leave = surfaceLeave,
      .preferred_buffer_scale = nullptr,
      .preferred_buffer_transform = nullptr,
  };

  void preferredFractionalScale(void* data, wp_fractional_scale_v1* /*fractionalScale*/, std::uint32_t scale) {
    static_cast<WaylandSurface*>(data)->onPreferredFractionalScale(scale);
  }

  const wp_fractional_scale_v1_listener kFractionalScaleListener = {
      .preferred_scale = preferredFractionalScale,
  };

  InputRect boundsForRects(const std::vector<InputRect>& rects) {
    if (rects.empty()) {
      return {};
    }

    int minX = rects.front().x;
    int minY = rects.front().y;
    int maxX = rects.front().x + rects.front().width;
    int maxY = rects.front().y + rects.front().height;
    for (const auto& rect : rects) {
      minX = std::min(minX, rect.x);
      minY = std::min(minY, rect.y);
      maxX = std::max(maxX, rect.x + rect.width);
      maxY = std::max(maxY, rect.y + rect.height);
    }

    return InputRect{minX, minY, maxX - minX, maxY - minY};
  }

  std::string rectListPreview(const std::vector<InputRect>& rects) {
    if (rects.empty()) {
      return "[]";
    }

    constexpr std::size_t kPreviewCount = 6;
    const std::size_t previewCount = std::min(kPreviewCount, rects.size());
    std::string out = "[";
    for (std::size_t i = 0; i < previewCount; ++i) {
      const auto& rect = rects[i];
      if (i > 0) {
        out += ' ';
      }
      out += std::format("{}:{}+{}x{}", rect.x, rect.y, rect.width, rect.height);
    }
    if (rects.size() > previewCount) {
      out += std::format(" +{}", rects.size() - previewCount);
    }
    out += ']';
    return out;
  }

  std::string outputLabelForSurface(const WaylandConnection& connection, wl_surface* surface) {
    wl_output* wlOutput = connection.outputForSurface(surface);
    const WaylandOutput* output = connection.findOutputByWl(wlOutput);
    if (output == nullptr) {
      return "unknown";
    }
    if (!output->connectorName.empty()) {
      return output->connectorName;
    }
    return std::format("#{}", output->name);
  }

  wl_region* createRegion(WaylandConnection& connection, const std::vector<InputRect>& rects) {
    wl_region* region = wl_compositor_create_region(connection.compositor());
    if (region == nullptr) {
      return nullptr;
    }
    for (const auto& r : rects) {
      wl_region_add(region, r.x, r.y, r.width, r.height);
    }
    return region;
  }

} // namespace

WaylandSurface::WaylandSurface(WaylandConnection& connection) : m_connection(connection) {}

WaylandSurface::~WaylandSurface() { destroySurface(); }

void WaylandSurface::setOutputChangedCallback(OutputChangedCallback callback) {
  m_outputChangedCallback = std::move(callback);
}

void WaylandSurface::handleFrameDone(void* data, wl_callback* callback, std::uint32_t callbackData) {
  auto* self = static_cast<WaylandSurface*>(data);
  if (callback != nullptr) {
    wl_callback_destroy(callback);
  }
  self->m_frameCallback = nullptr;
  self->frameDone(callbackData);
}

void WaylandSurface::onSurfaceOutputEnter(wl_surface* surface, wl_output* output) {
  if (surface != m_surface || output == nullptr) {
    return;
  }
  m_connection.notifySurfaceOutputEnter(surface, output);
  if (m_outputChangedCallback) {
    m_outputChangedCallback(output);
  }

  const WaylandOutput* outputInfo = m_connection.findOutputByWl(output);
  if (outputInfo == nullptr) {
    return;
  }

  updateOutputScale(outputInfo->scale, static_cast<std::uint32_t>(std::max(1, outputInfo->configuredScaleNumerator)));
}

void WaylandSurface::onSurfaceOutputLeave(wl_surface* surface, wl_output* output) {
  if (surface != m_surface || output == nullptr) {
    return;
  }
  m_connection.notifySurfaceOutputLeave(surface, output);
  if (m_outputChangedCallback) {
    m_outputChangedCallback(m_connection.outputForSurface(m_surface));
  }
}

bool WaylandSurface::isLive(const wl_surface* surface) { return liveSurfaces().contains(surface); }

bool WaylandSurface::isLive(const Surface* surface) noexcept {
  return surface != nullptr
      && std::ranges::any_of(liveSurfaces(), [surface](const auto& entry) { return entry.second == surface; });
}

WaylandSurface* WaylandSurface::fromWl(const wl_surface* surface) {
  const auto it = liveSurfaces().find(surface);
  return it != liveSurfaces().end() ? it->second : nullptr;
}

wl_surface* WaylandSurface::wlOf(const Surface* surface) {
  const auto* wayland = dynamic_cast<const WaylandSurface*>(surface);
  return wayland != nullptr ? wayland->wlSurface() : nullptr;
}

bool WaylandSurface::createWlSurface() {
  m_surface = wl_compositor_create_surface(m_connection.compositor());
  if (m_surface == nullptr) {
    return false;
  }
  liveSurfaces().emplace(m_surface, this);
  trace("create-wl-surface");
  wl_surface_add_listener(m_surface, &kSurfaceListener, this);

  initializeSurfaceScaleProtocol();
  attachRenderTarget();
  return true;
}

std::unique_ptr<NativeEglWindow> WaylandSurface::createNativeWindow() {
  return std::make_unique<WaylandEglWindow>(m_surface);
}

void WaylandSurface::requestFrameCallback() {
  m_frameCallback = wl_surface_frame(m_surface);
  if (m_frameCallback != nullptr) {
    wl_callback_add_listener(m_frameCallback, &kFrameListener, this);
  }
}

void WaylandSurface::cancelFrameCallback() {
  if (m_frameCallback != nullptr) {
    wl_callback_destroy(m_frameCallback);
    m_frameCallback = nullptr;
  }
}

void WaylandSurface::commitNative() {
  if (m_frameStats != nullptr) {
    m_frameStats->stateCommit();
  }
  m_uncommittedState = false;
  wl_surface_commit(m_surface);
}

bool WaylandSurface::scalesByViewport() const noexcept { return m_fractionalScale != nullptr && m_viewport != nullptr; }

void WaylandSurface::initializeSurfaceScaleProtocol() {
  if (m_surface == nullptr || !m_connection.hasFractionalScale()) {
    return;
  }

  auto* viewporter = m_connection.viewporter();
  auto* fractionalScaleManager = m_connection.fractionalScaleManager();
  if (viewporter == nullptr || fractionalScaleManager == nullptr) {
    return;
  }

  m_viewport = wp_viewporter_get_viewport(viewporter, m_surface);
  m_fractionalScale = wp_fractional_scale_manager_v1_get_fractional_scale(fractionalScaleManager, m_surface);
  if (m_fractionalScale != nullptr) {
    wp_fractional_scale_v1_add_listener(m_fractionalScale, &kFractionalScaleListener, this);
  }

  // Fractional-scale-v1 requires wl_surface buffer scale to remain 1; viewport
  // destination keeps the surface-local size equal to the role configure size.
  wl_surface_set_buffer_scale(m_surface, 1);
}

void WaylandSurface::applyNativeScale() {
  if (m_surface == nullptr) {
    return;
  }

  if (scalesByViewport()) {
    wl_surface_set_buffer_scale(m_surface, 1);
    if (width() > 0 && height() > 0) {
      constexpr auto kMaxViewportExtent = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max());
      if (width() > kMaxViewportExtent || height() > kMaxViewportExtent) {
        kLog.warn("skipping viewport destination with out-of-range size {}x{}", width(), height());
      } else {
        wp_viewport_set_destination(m_viewport, static_cast<std::int32_t>(width()), static_cast<std::int32_t>(height()));
      }
    }
    return;
  }

  wl_surface_set_buffer_scale(m_surface, std::max(1, bufferScale()));
}

bool WaylandSurface::showPlain(const Color& color) {
  auto* manager = m_connection.singlePixelBuffers();
  if (m_surface == nullptr || manager == nullptr || !configured() || !scalesByViewport()) {
    return false;
  }
  const auto premultiplied = [&color](float channel) {
    constexpr double kFull = std::numeric_limits<std::uint32_t>::max();
    return static_cast<std::uint32_t>(std::clamp(static_cast<double>(channel) * color.a, 0.0, 1.0) * kFull);
  };
  wl_buffer* buffer = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
      manager, premultiplied(color.r), premultiplied(color.g), premultiplied(color.b), premultiplied(1.0F)
  );
  static constexpr wl_buffer_listener kListener{
      .release = [](void* /*data*/, wl_buffer* released) { wl_buffer_destroy(released); },
  };
  wl_buffer_add_listener(buffer, &kListener, nullptr);
  applyNativeScale();
  wl_surface_attach(m_surface, buffer, 0, 0);
  wl_surface_damage_buffer(m_surface, 0, 0, 1, 1);
  commitNative();
  // The shown buffer is no frame of the target, so the next frame draws and damages all of it.
  renderTarget().forgetPixels();
  return true;
}

void WaylandSurface::onPreferredFractionalScale(std::uint32_t numerator) {
  if (numerator == 0 || numerator == preferredScaleNumerator()) {
    return;
  }
  kLog.debug(
      "fractional scale preferred output={} surface={} scale={:.3F} raw={}/120 logical={}x{}",
      outputLabelForSurface(m_connection, m_surface), static_cast<const void*>(m_surface),
      std::max(1.0F, static_cast<float>(numerator) / 120.0F), numerator, width(), height()
  );
  setPreferredScaleNumerator(numerator);
}

void WaylandSurface::setInputRegion(const std::vector<InputRect>& rects) {
  if (m_surface == nullptr) {
    return;
  }
  wl_region* region = createRegion(m_connection, rects);
  if (region == nullptr) {
    return;
  }
  wl_surface_set_input_region(m_surface, region);
  wl_region_destroy(region);
}

void WaylandSurface::setOpaqueRegion(const std::vector<InputRect>& rects) {
  if (m_surface == nullptr) {
    return;
  }
  wl_region* region = createRegion(m_connection, rects);
  if (region == nullptr) {
    return;
  }
  wl_surface_set_opaque_region(m_surface, region);
  wl_region_destroy(region);
  m_opaque = false; // not the whole surface: a later setOpaque(true) must still apply
}

void WaylandSurface::setOpaque(bool opaque) {
  if (m_surface == nullptr || m_opaque == opaque) {
    return;
  }
  if (!opaque) {
    wl_surface_set_opaque_region(m_surface, nullptr);
    m_opaque = false;
    return;
  }
  // The compositor clips the region to the surface, so it stays valid across resizes.
  wl_region* region = createRegion(
      m_connection, {{0, 0, std::numeric_limits<std::int32_t>::max(), std::numeric_limits<std::int32_t>::max()}}
  );
  if (region == nullptr) {
    return;
  }
  wl_surface_set_opaque_region(m_surface, region);
  wl_region_destroy(region);
  m_opaque = true;
}

bool WaylandSurface::prepareBlurEffect() {
  if (m_surface == nullptr) {
    trace("blur-effect-skip-no-surface");
    return false;
  }
  if (!m_connection.hasBackgroundEffectBlur()) {
    trace("blur-effect-skip-no-protocol");
    return false;
  }
  if (m_backgroundEffect != nullptr) {
    return true;
  }

  auto* manager = m_connection.backgroundEffectManager();
  if (manager == nullptr) {
    trace("blur-effect-skip-no-manager");
    return false;
  }
  m_backgroundEffect = ext_background_effect_manager_v1_get_background_effect(manager, m_surface);
  if (m_backgroundEffect == nullptr) {
    trace("blur-effect-skip-create-failed");
    return false;
  }
  trace("blur-effect-create");
  return true;
}

void WaylandSurface::traceBlurRegion(std::string_view event, const std::vector<InputRect>& rects) const {
  if (!traceEnabled()) {
    return;
  }

  const InputRect bounds = boundsForRects(rects);
  const int right = bounds.x + bounds.width;
  const int bottom = bounds.y + bounds.height;
  const bool fullSurface = !rects.empty()
      && width() > 0
      && height() > 0
      && bounds.x <= 0
      && bounds.y <= 0
      && right >= static_cast<int>(width())
      && bottom >= static_cast<int>(height());
  kLog.debug(
      "blur-trace {} name={} self={} phase={} logical={}x{} scale={:.3F} rects={} bounds={}:{}+{}x{} "
      "full_surface={} sample={}",
      event, debugName().empty() ? std::string_view("surface") : std::string_view(debugName()),
      static_cast<const void*>(this), uiPhaseName(currentUiPhase()), width(), height(), effectiveBufferScale(),
      rects.size(), bounds.x, bounds.y, bounds.width, bounds.height, fullSurface, rectListPreview(rects)
  );
}

void WaylandSurface::setBlurRegion(const std::vector<InputRect>& rects) {
  if (!prepareBlurEffect()) {
    return;
  }

  // Hyprland renders a fully off-surface non-empty blur region as full-surface blur, so send null instead.
  const bool hasVisibleRegion = regionIntersectsBounds(rects, width(), height());
  wl_region* region = nullptr;
  if (hasVisibleRegion) {
    region = createRegion(m_connection, rects);
    if (region == nullptr) {
      trace("blur-set-skip-region-failed");
      return;
    }
  }
  const char* traceLabel = "blur-set";
  if (!hasVisibleRegion) {
    traceLabel = rects.empty() ? "blur-set-empty" : "blur-set-offsurface";
  }
  traceBlurRegion(traceLabel, rects);
  ext_background_effect_surface_v1_set_blur_region(m_backgroundEffect, region);
  if (region != nullptr) {
    wl_region_destroy(region);
  }
}

void WaylandSurface::clearBlurRegion() {
  if (m_backgroundEffect == nullptr) {
    trace("blur-clear-no-effect");
    return;
  }
  trace("blur-clear-destroy");
  ext_background_effect_surface_v1_destroy(m_backgroundEffect);
  m_backgroundEffect = nullptr;
}

DskSurfaceClient* WaylandSurface::dsk() {
  if (m_dsk == nullptr && m_surface != nullptr && m_connection.dskSurfaceManager() != nullptr) {
    m_dsk = std::make_unique<DskSurfaceClient>(m_connection.dskSurfaceManager(), m_surface);
    m_dsk->setOnPresence([this](std::uint32_t presence) { setPresence(static_cast<SurfacePresence>(presence)); });
    m_dsk->setOnMoving([this](bool moving) { setMoving(moving); });
  }
  return m_dsk.get();
}

void WaylandSurface::setShownInCaptures(bool shown) {
  if (DskSurfaceClient* client = dsk(); client != nullptr && client->setCaptureExcluded(!shown)) {
    noteUncommittedCommand();
  }
}

void WaylandSurface::announceGlass(const std::optional<OpeningGlass>& glass) {
  DskSurfaceClient* client = glass ? dsk() : nullptr;
  if (client == nullptr) {
    return;
  }
  const auto* from = dynamic_cast<const WaylandSurface*>(glass->goesOnFrom);
  client->announceGlass(glass->role, glass->rect, from != nullptr ? from->m_dsk.get() : nullptr);
  readEventsBeforeFirstRender();
  client->setOnInk([this](glass::Ink ink, bool animate) {
    m_openInk = ink;
    for (CardShape& shape : m_cardShapes) {
      if (shape.inkRoot != nullptr && glass::choosesAtOpen(shape.role)) {
        shape.ink.take(ink);
        shape.ink.show(*shape.inkRoot, shape.role, animate);
        requestRedraw();
      }
    }
  });
}

void WaylandSurface::CardShape::set(DskSurfaceClient::Property property, const DskSurfaceClient::Value& value) {
  std::optional<DskSurfaceClient::Value>& last = sent[static_cast<std::size_t>(property)];
  if (last == value) {
    return;
  }
  client->set(property, value);
  last = value;
}

void WaylandSurface::CardShape::hide() {
  inkRoot = nullptr;
  // The compositor chooses again when the glass comes back.
  ink = {};
  set(DskSurfaceClient::Property::Clip, {});
}

bool WaylandSurface::supportsPopupGlassMotion() {
  DskSurfaceClient* client = dsk();
  return client != nullptr && client->hasPopupGlassMotion();
}

bool WaylandSurface::supportsGlassRoles() {
  DskSurfaceClient* client = dsk();
  return client != nullptr && client->hasGlassRoles();
}

void WaylandSurface::moveGlassCard(const GlassRect& rect, float radius, float opacity) {
  if (m_cardMode != CardMode::Shapes || m_cardShapes.empty() || m_dsk == nullptr || !m_dsk->hasPopupGlassMotion()) {
    return;
  }
  CardShape& shape = m_cardShapes.front();
  const double w = rect.width;
  const double h = rect.height;
  shape.set(DskSurfaceClient::Property::Clip, {rect.x, rect.y, w, h});
  shape.set(DskSurfaceClient::Property::Radius, {std::min({static_cast<double>(radius), w * 0.5, h * 0.5}), 0.0, 0.0, 0.0});
  shape.set(DskSurfaceClient::Property::Opacity, {std::clamp(opacity, 0.0F, 1.0F), 0.0, 0.0, 0.0});
}

bool WaylandSurface::setGlassCards(std::span<const GlassCard> cards) {
  DskSurfaceClient* client = dsk();
  const bool rotated = std::ranges::any_of(cards, [](const GlassCard& card) { return card.rotation != 0.0F; });
  const bool cornered = std::ranges::any_of(cards, [](const GlassCard& card) {
    return std::holds_alternative<GlassCorners>(card.radius);
  });
  if (client == nullptr || !client->hasShapes() || (rotated && !client->hasRotationProperty())
      || (cornered && !client->hasCornersProperty())) {
    if (m_cardMode == CardMode::Shapes) {
      hideCardShapes();
    }
    std::vector<InputRect> region = glassRegion(cards);
    if (m_cardMode != CardMode::Region || region != m_cardRegion) {
      setBlurRegion(region);
      m_cardRegion = std::move(region);
    }
    m_cardMode = CardMode::Region;
    return false;
  }
  if (m_cardMode == CardMode::Region) {
    clearBlurRegion();
  }
  m_cardMode = CardMode::Shapes;
  while (m_cardShapes.size() < cards.size()) {
    const auto i = m_cardShapes.size();
    auto shape = std::make_unique<DskShapeClient>(*client);
    shape->setOnInk([this, i](glass::Ink ink, bool animate) {
      CardShape& current = m_cardShapes[i];
      current.ink.take(ink);
      if (current.inkRoot != nullptr) {
        if (glass::choosesAtOpen(current.role)) {
          m_openInk = ink;
        }
        current.ink.show(*current.inkRoot, current.role, animate);
        requestRedraw();
      }
    });
    m_cardShapes.push_back(CardShape{.client = std::move(shape)});
  }
  const bool roles = m_dsk->hasGlassRoles();
  const auto isRole = [roles](const GlassCard& card) { return roles && card.role.has_value(); };
  const bool compositorTint = m_dsk->hasTintProperty() && Style::compositorDrawsTint();
  hideCardShapes(cards.size());
  for (std::size_t i = 0; i < cards.size(); ++i) {
    CardShape& shape = m_cardShapes[i];
    const GlassCard& card = cards[i];
    const bool role = isRole(card);
    shape.inkRoot = role ? card.inkRoot : nullptr;
    if (shape.inkRoot != nullptr) {
      shape.role = *card.role;
      if (!shape.ink.told() && glass::choosesAtOpen(shape.role) && m_openInk) {
        shape.ink.take(*m_openInk);
      }
      shape.ink.show(*shape.inkRoot, shape.role);
    } else if (card.inkRoot != nullptr) {
      applyIslandTone(*card.inkRoot);
    }
    const double w = card.rect.width;
    const double h = card.rect.height;
    shape.set(DskSurfaceClient::Property::Clip, {card.rect.x, card.rect.y, w, h});
    const float* radius = std::get_if<float>(&card.radius);
    shape.set(
        DskSurfaceClient::Property::Radius,
        {radius != nullptr ? std::min({static_cast<double>(*radius), w * 0.5, h * 0.5}) : 0.0, 0.0, 0.0, 0.0}
    );
    if (m_dsk->hasRotationProperty()) {
      shape.set(DskSurfaceClient::Property::Rotation, {static_cast<double>(card.rotation), 0.0, 0.0, 0.0});
    }
    if (m_dsk->hasCornersProperty()) {
      const GlassCorners corners = radius != nullptr ? GlassCorners{} : std::get<GlassCorners>(card.radius);
      const Radii& c = corners.radii;
      shape.set(DskSurfaceClient::Property::Corners, {c.tl, c.tr, c.br, c.bl});
      shape.set(DskSurfaceClient::Property::Join, {0.0, 0.0, corners.flareAcross ? 1.0 : 0.0, 0.0});
    }
    if (m_dsk->hasPopupGlassMotion()) {
      shape.set(DskSurfaceClient::Property::Opacity, {std::clamp(card.opacity, 0.0F, 1.0F), 0.0, 0.0, 0.0});
    }
    if (roles) {
      shape.set(DskSurfaceClient::Property::Group, {static_cast<double>(card.inkGroup), 0.0, 0.0, 0.0});
      shape.set(
          DskSurfaceClient::Property::Role, role ? DskSurfaceClient::roleValue(*card.role) : DskSurfaceClient::Value{}
      );
      const int level = role && card.shadow ? glass::shadowLevel(*card.role) : 0;
      shape.set(DskSurfaceClient::Property::Elevation, {static_cast<double>(level), 0.0, 0.0, 0.0});
    }
    if (role) {
      continue;
    }
    setGlassMaterial(shape, *m_dsk, Style::reduceTransparency() ? nullptr : &card.material);
    if (m_dsk->hasTintProperty()) {
      shape.set(
          DskSurfaceClient::Property::Tint,
          glassTintValue(materialRole(), compositorTint ? card.material.tint : 0.0F, card.node)
      );
    }
  }
  return compositorTint || (!cards.empty() && std::ranges::all_of(cards, isRole));
}

void WaylandSurface::clearGlassCard() {
  switch (m_cardMode) {
  case CardMode::None:
    break;
  case CardMode::Shapes:
    hideCardShapes();
    break;
  case CardMode::Region:
    clearBlurRegion();
    break;
  }
  m_cardMode = CardMode::None;
}

void WaylandSurface::hideCardShapes(std::size_t from) {
  const auto opens = [](const CardShape& shape) {
    return shape.inkRoot != nullptr && glass::choosesAtOpen(shape.role);
  };
  const bool showed = std::ranges::any_of(m_cardShapes, opens);
  for (std::size_t i = from; i < m_cardShapes.size(); ++i) {
    m_cardShapes[i].hide();
  }
  if (showed && std::ranges::none_of(m_cardShapes, opens)) {
    m_openInk.reset();
  }
}

FrameStatsSink* WaylandSurface::frameStats(bool create) {
  if (create
      && m_frameStats == nullptr
      && m_surface != nullptr
      && FrameStats::enabled()
      && m_connection.presentation() != nullptr) {
    m_frameStats = std::make_unique<FrameStats>(
        m_connection.presentation(), m_surface, debugName().empty() ? std::string("surface") : debugName()
    );
  }
  return m_frameStats.get();
}

void WaylandSurface::destroySurface() {
  m_frameStats.reset();
  cancelFrameCallback();
  releaseRenderState();
  m_cardShapes.clear();
  m_cardMode = CardMode::None;
  m_dsk.reset();

  if (m_backgroundEffect != nullptr) {
    ext_background_effect_surface_v1_destroy(m_backgroundEffect);
    m_backgroundEffect = nullptr;
  }

  if (m_fractionalScale != nullptr) {
    wp_fractional_scale_v1_destroy(m_fractionalScale);
    m_fractionalScale = nullptr;
  }

  if (m_viewport != nullptr) {
    wp_viewport_destroy(m_viewport);
    m_viewport = nullptr;
  }

  if (m_surface != nullptr) {
    liveSurfaces().erase(m_surface);
    wl_surface_destroy(m_surface);
    m_surface = nullptr;
    m_opaque = false;
  }
}
