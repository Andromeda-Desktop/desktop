#include "render/render_context.h"

#include "core/files/resource_paths.h"
#include "core/log.h"
#include "core/scoped_timer.h"
#include "core/sys/sys.h"
#include "core/ui_phase.h"
#include "render/backend/render_backend.h"
#include "render/core/galaxy_draw.h"
#include "render/core/live_art_draw.h"
#include "render/core/live_scene_draw.h"
#include "render/core/pixel_snap.h"
#include "render/core/texture_handle.h"
#include "render/core/texture_manager.h"
#include "render/core/wallpaper_types.h"
#include "render/gl_shared_context.h"
#include "render/programs/rect_program.h"
#include "render/programs/smooth_corner_glsl.h"
#include "render/render_target.h"
#include "render/scene/audio_spectrum_node.h"
#include "render/scene/countdown_ring_node.h"
#include "render/scene/effect_node.h"
#include "render/scene/fancy_audio_visualizer_node.h"
#include "render/scene/fingerprint_node.h"
#include "render/scene/galaxy_node.h"
#include "render/scene/live_art_node.h"
#include "render/scene/live_scene_node.h"
#include "render/scene/glyph_node.h"
#include "render/scene/graph_node.h"
#include "render/scene/image_node.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "render/scene/screen_corner_node.h"
#include "render/scene/shader_scene_node.h"
#include "render/scene/spinner_node.h"
#include "render/scene/terminal_grid_node.h"
#include "render/scene/text_node.h"
#include "render/scene/texture_shader_node.h"
#include "render/scene/wallpaper_node.h"
#include "util/bounded_cache.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fontconfig/fontconfig.h>
#include <format>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  // Logical px a shadow blurred by `blur` reaches past its offset copy: blurReach(round(blur x scale)) / scale stays
  // within 1.5 x blur + 3 at every scale >= 1.
  float shadowReach(float blur) noexcept { return blur > 0.0F ? 1.5F * blur + 3.0F : 0.0F; }

  constexpr Logger kLog("render");
  constexpr float kSlowRenderOperationDebugMs = 50.0F;
  constexpr float kSlowRenderOperationWarnMs = 1000.0F;
  constexpr float kPaintCullSlack = 16.0F;
  // A node's sub-rect damage already holds its content overhang; one pixel covers edge antialiasing.
  constexpr float kPartialDamageSlack = 1.0F;
  constexpr auto kGpuCacheIdleExpiry = std::chrono::seconds(15);
  constexpr auto kCacheExpirySlack = std::chrono::seconds(1);

} // namespace

namespace {

  float elapsedSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
  }

  template <typename... Args> void logSlowRenderOperation(float ms, std::format_string<Args...> fmt, Args&&... args) {
    if (ms >= kSlowRenderOperationWarnMs) {
      kLog.warn(fmt, std::forward<Args>(args)...);
    } else if (ms >= kSlowRenderOperationDebugMs) {
      kLog.debug(fmt, std::forward<Args>(args)...);
    }
  }

  RenderScissor
  scissorForClip(float sw, float sh, float bw, float bh, float left, float top, float right, float bottom) {
    const float scaleX = sw > 0.0F ? bw / sw : 1.0F;
    const float scaleY = sh > 0.0F ? bh / sh : 1.0F;
    const auto clampX = [bw](std::int32_t value) {
      return std::clamp(value, std::int32_t{0}, static_cast<std::int32_t>(std::ceil(bw)));
    };
    const auto clampY = [bh](std::int32_t value) {
      return std::clamp(value, std::int32_t{0}, static_cast<std::int32_t>(std::ceil(bh)));
    };

    // Round clip edges independently in buffer space. Rounding the size after
    // flooring the origin can drop the final column/row for fractional origins.
    const std::int32_t x0 = clampX(static_cast<std::int32_t>(std::floor(left * scaleX)));
    const std::int32_t x1 = clampX(static_cast<std::int32_t>(std::ceil(right * scaleX)));
    const std::int32_t y0 = clampY(static_cast<std::int32_t>(std::floor((sh - bottom) * scaleY)));
    const std::int32_t y1 = clampY(static_cast<std::int32_t>(std::ceil((sh - top) * scaleY)));
    return RenderScissor{
        .x = x0,
        .y = y0,
        .width = std::max(std::int32_t{0}, x1 - x0),
        .height = std::max(std::int32_t{0}, y1 - y0),
    };
  }

  RenderScissor intersectScissors(const RenderScissor& a, const RenderScissor& b) {
    const std::int32_t x0 = std::max(a.x, b.x);
    const std::int32_t y0 = std::max(a.y, b.y);
    return RenderScissor{
        .x = x0,
        .y = y0,
        .width = std::max(std::int32_t{0}, std::min(a.x + a.width, b.x + b.width) - x0),
        .height = std::max(std::int32_t{0}, std::min(a.y + a.height, b.y + b.height) - y0),
    };
  }

  DamageRect intersectRects(const DamageRect& a, const DamageRect& b) {
    return {std::max(a.x0, b.x0), std::max(a.y0, b.y0), std::min(a.x1, b.x1), std::min(a.y1, b.y1)};
  }

  bool paints(const Node* node) {
    return node->visible()
        && (node->type() != NodeType::Base
            || std::ranges::any_of(node->children(), [](const auto& child) { return paints(child.get()); }));
  }

  template <typename Fn> void forEachChildInPaintOrder(const Node* node, Fn&& fn) {
    for (const Node* child : node->childrenInPaintOrder()) {
      fn(child);
    }
  }

  // True when `area` reaches outside a corner arc of `box` shrunk by `inset` (radii shrink with it); 1 px covers the
  // edge. The point of `area` nearest a box corner is the one farthest outside that corner's arc.
  bool reachesOutsideCorners(DamageRect box, const Radii& radii, float scale, float inset, const DamageRect& area) {
    box = {box.x0 + inset, box.y0 + inset, box.x1 - inset, box.y1 - inset};
    const DamageRect a{std::max(box.x0, area.x0), std::max(box.y0, area.y0), std::min(box.x1, area.x1),
                       std::min(box.y1, area.y1)};
    if (a.empty()) {
      return false;
    }
    const float maxR = std::min(box.x1 - box.x0, box.y1 - box.y0) / 2.0F;
    const auto outside = [&](float radius, float px, float py, float cornerX, float cornerY) {
      return smooth_corner::cornerDistance(std::abs(px - cornerX), std::abs(py - cornerY), radius * scale - inset, maxR)
          > -1.0F;
    };
    return outside(radii.tl, a.x0, a.y0, box.x0, box.y0) || outside(radii.tr, a.x1, a.y0, box.x1, box.y0)
        || outside(radii.br, a.x1, a.y1, box.x1, box.y1) || outside(radii.bl, a.x0, a.y1, box.x0, box.y1);
  }

  // True when the node fills all of `area` with fully opaque pixels. Only solid, axis-aligned rects at full opacity
  // count; the cover stays inside the corners, the border and the anti-aliased edge.
  bool coversOpaque(const Node* node, const Mat3& world, float opacity, const DamageRect& bounds, const DamageRect& area) {
    if (opacity < 1.0F || world.m[1] != 0.0F || world.m[3] != 0.0F || world.m[0] <= 0.0F || world.m[4] <= 0.0F) {
      return false;
    }
    if (node->type() == NodeType::TerminalGrid) {
      // The background fill (TerminalGridProgram::drawFill) paints the node box unblended. A pass is whole buffer
      // pixels, so inside the box every pixel centre is.
      return static_cast<const TerminalGridNode*>(node)->backgroundAlpha() >= 1.0F && bounds.contains(area);
    }
    if (node->type() == NodeType::LiveArt) {
      return static_cast<const LiveArtNode*>(node)->art() != nullptr && bounds.contains(area);
    }
    if (node->type() == NodeType::LiveScene) {
      return static_cast<const LiveSceneNode*>(node)->opaque() && bounds.contains(area);
    }
    if (node->type() != NodeType::Rect) {
      return false;
    }
    const RoundedRectStyle& style = static_cast<const RectNode*>(node)->style();
    if (style.fillMode != FillMode::Solid || style.fill.a < 1.0F || style.invertFill || style.outerShadow != OuterShadow::None
        || style.shadowExclusion || style.logicalInset != RectInsets{} || style.corners != CornerShapes{}) {
      return false;
    }
    const float scale = std::max(world.m[0], world.m[4]);
    const float inset = (style.borderWidth + style.softness + 1.0F) * scale;
    const DamageRect cover{bounds.x0 + inset, bounds.y0 + inset, bounds.x1 - inset, bounds.y1 - inset};
    return cover.contains(area) && !reachesOutsideCorners(bounds, style.radius, scale, inset, area);
  }


  std::optional<DamageRect> paintBounds(const Node* node, const Mat3& world) {
    if (node->type() == NodeType::Base) {
      return std::nullopt;
    }
    if (node->type() == NodeType::Rect) {
      // A rect whose glass the compositor draws holds a place and no pixels.
      const auto& style = static_cast<const RectNode*>(node)->style();
      if (RectProgram::batchable(style) && !RectProgram::paints(node->width(), node->height(), style)) {
        return std::nullopt;
      }
    }
    float left = 0.0F;
    float top = 0.0F;
    float right = 0.0F;
    float bottom = 0.0F;
    Node::transformedBounds(node, world, left, top, right, bottom);
    float pad = kPaintCullSlack;
    if (node->type() == NodeType::Text) {
      const auto* text = static_cast<const TextNode*>(node);
      // A text node has no size: it paints its measured extent around the baseline origin.
      const DamageRect& e = text->paintExtent();
      for (const Vec2 corner :
           {world.transformPoint(e.x0, e.y0), world.transformPoint(e.x1, e.y0), world.transformPoint(e.x1, e.y1),
            world.transformPoint(e.x0, e.y1)}) {
        left = std::min(left, corner.x);
        top = std::min(top, corner.y);
        right = std::max(right, corner.x);
        bottom = std::max(bottom, corner.y);
      }
      pad += std::max(std::abs(text->shadowOffsetX()), std::abs(text->shadowOffsetY())) + shadowReach(text->shadowBlur());
    } else if (node->type() == NodeType::Rect) {
      // Same overhang as the rect quad (RectProgram::draw: border + softness + 2 px).
      const auto& style = static_cast<const RectNode*>(node)->style();
      pad = std::max(pad, style.borderWidth + style.softness + 2.0F);
    } else if (node->type() == NodeType::Glyph) {
      const auto* glyph = static_cast<const GlyphNode*>(node);
      // A glyph node has no size: its ink sits in the em box above and right of the baseline origin, plus half an em.
      const float s = glyph->fontSize();
      for (const Vec2 corner : {world.transformPoint(-0.5F * s, -1.5F * s), world.transformPoint(1.5F * s, -1.5F * s),
                                world.transformPoint(1.5F * s, 0.5F * s), world.transformPoint(-0.5F * s, 0.5F * s)}) {
        left = std::min(left, corner.x);
        top = std::min(top, corner.y);
        right = std::max(right, corner.x);
        bottom = std::max(bottom, corner.y);
      }
      pad += std::max(std::abs(glyph->shadowOffsetX()), std::abs(glyph->shadowOffsetY())) + shadowReach(glyph->shadowBlur());
    }
    // The pads above are local units; a scaled or rotated node moves its overhang up to its largest axis scale.
    const Vec2 o = world.transformPoint(0.0F, 0.0F);
    const Vec2 ax = world.transformPoint(1.0F, 0.0F);
    const Vec2 ay = world.transformPoint(0.0F, 1.0F);
    pad *= std::max(1.0F, std::max(std::hypot(ax.x - o.x, ax.y - o.y), std::hypot(ay.x - o.x, ay.y - o.y)));
    return DamageRect{left - pad, top - pad, right + pad, bottom + pad};
  }

  // Adds what changed under `node` since the last frame and records the new painted bounds. A node whose own paint
  // changed (position, opacity, style) repaints its whole subtree. False when the frame needs a full repaint.
  // `clip`: ancestors' clipChildren area, old and new united; pixels outside it never change.
  bool collectDamage(
      Node* node, const Mat3& parentTransform, bool subtreeChanged, const std::optional<DamageRect>& clip,
      DamageRegion& out
  ) {
    if (!subtreeChanged && !node->paintDirty() && !node->layoutDirty()) {
      return true;
    }
    if (!node->visible() || node->opacity() <= 0.0F) {
      Node::takePaintedBounds(node, out);
      return true;
    }
    if (node->type() == NodeType::RenderProxy) {
      return false;
    }
    node->markPaintedSubtree();
    const Mat3 world = parentTransform * node->localTransform();
    const std::optional<DamageRect> bounds = paintBounds(node, world);
    const bool whole = subtreeChanged || node->selfPaintDirty();
    const auto add = [&clip, &out](const DamageRect& r) {
      const DamageRect cut = clip ? DamageRect{std::max(r.x0, clip->x0), std::max(r.y0, clip->y0),
                                               std::min(r.x1, clip->x1), std::min(r.y1, clip->y1)}
                                  : r;
      if (!cut.empty()) {
        out.add(cut);
      }
    };
    // The descendants' painted bounds may be stale: repaint the area that holds their pixels and refresh them all.
    const std::optional<DamageRect> staleArea = node->childArea();
    if (staleArea) {
      add(*staleArea);
      node->setChildArea(std::nullopt);
    }
    if (whole || node->paintedBounds() != bounds) {
      if (node->paintedBounds()) {
        add(*node->paintedBounds());
      }
      if (bounds) {
        add(*bounds);
      }
      node->setPaintedBounds(bounds);
    } else if (const DamageRegion* partial = node->partialDamage(); partial != nullptr) {
      for (const DamageRect& r : partial->rects()) {
        DamageRect w{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                     std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
        for (const Vec2 c : {world.transformPoint(r.x0, r.y0), world.transformPoint(r.x1, r.y0),
                             world.transformPoint(r.x1, r.y1), world.transformPoint(r.x0, r.y1)}) {
          w = {std::min(w.x0, c.x), std::min(w.y0, c.y), std::max(w.x1, c.x), std::max(w.y1, c.y)};
        }
        add(DamageRect{w.x0 - kPartialDamageSlack, w.y0 - kPartialDamageSlack, w.x1 + kPartialDamageSlack,
                       w.y1 + kPartialDamageSlack});
      }
    }
    std::optional<DamageRect> childClip = clip;
    if (node->clipChildren()) {
      // Same rect renderNode scissors children to. Until the node has a recorded clip, children stay unclipped here.
      const DamageRect box = node->clipBounds(world);
      if (const std::optional<DamageRect>& previous = node->paintedClip(); previous) {
        const DamageRect both = uniteRects(*previous, box);
        childClip = clip ? DamageRect{std::max(both.x0, clip->x0), std::max(both.y0, clip->y0),
                                      std::min(both.x1, clip->x1), std::min(both.y1, clip->y1)}
                         : both;
        // Children that did not change still show more or less of themselves when only the clip resized.
        if (!whole && *previous != box) {
          add(both);
        }
      }
      node->setPaintedClip(box);
    }
    // A moved node whose box fills its children's clip (scrolled content) repaints that whole clip anyway: record it
    // as the child area, and from the second such frame on skip the walk over every descendant.
    if (childClip && node->selfPaintDirty() && !node->children().empty()) {
      DamageRect box;
      Node::transformedBounds(node, world, box.x0, box.y0, box.x1, box.y1);
      if (box.contains(*childClip)) {
        node->setChildArea(childClip);
        if (staleArea) {
          add(*childClip);
          return true;
        }
      }
    }
    for (const auto& child : node->children()) {
      if (!collectDamage(child.get(), world, whole || staleArea.has_value(), childClip, out)) {
        return false;
      }
    }
    return true;
  }

} // namespace

RenderContext::RenderContext() = default;

RenderContext::~RenderContext() { cleanup(); }

void RenderContext::initialize(GlSharedContext& shared) {
  initializeText();
  attachGl(shared);
}

void RenderContext::initializeText() {
  cleanup();
  // Pango handles font fallback via Fontconfig automatically — no explicit chain.
  m_textRenderer.initialize(nullptr, nullptr);
  m_glyphRenderer.initialize(paths::assetPath("fonts/noctalia-tabler.ttf").string(), nullptr, nullptr);
  m_textRenderer.setFontFamily(m_textFontFamily);
  m_textRenderer.setBaseDirection(m_textBaseDirRtl);
  ++m_textMetricsVersion;
}

void RenderContext::attachGlLater(std::function<void()> attach) {
  if (m_glState != GlState::None) {
    throw std::logic_error("RenderContext: GL is already attached or pending");
  }
  m_glAttach = std::move(attach);
  m_glState = GlState::Pending;
}

void RenderContext::attachGl(GlSharedContext& shared) {
  if (m_glState == GlState::Ready) {
    throw std::logic_error("RenderContext: GL is already attached");
  }
  m_shared = &shared;
  m_backend = createDefaultRenderBackend();
  m_backend->initialize(shared);
  m_backend->textureManager().probeExtensions();
  m_textRenderer.attachBackend(m_backend.get(), &m_backend->textureManager());
  m_glyphRenderer.attachBackend(m_backend.get(), &m_backend->textureManager());
  m_graphicsResetPending = false;
  m_glState = GlState::Ready;
}

bool RenderContext::ensureGl() {
  if (m_glState == GlState::Pending) {
    const std::function<void()> attach = std::exchange(m_glAttach, {});
    m_glState = GlState::Failed; // attach sets Ready through attachGl()
    attach();
  }
  return m_glState == GlState::Ready;
}

RenderBackend& RenderContext::backend() {
  ensureGl();
  return *m_backend;
}

void RenderContext::restoreAfterGraphicsReset(GlSharedContext& shared) {
  if (m_backend == nullptr) {
    throw std::runtime_error("cannot restore an uninitialized render context");
  }
  m_shared = &shared;
  m_backend->initialize(shared);
  m_backend->textureManager().probeExtensions();
  invalidateGpuResourcesNextFrame();
}

void RenderContext::prepareForGraphicsReset() {
  if (m_backend == nullptr) {
    return;
  }

  m_textRenderer.abandonGlyphTextures();
  m_glyphRenderer.abandonGlyphTextures();
  m_backend->abandonAfterGraphicsReset();
}

void RenderContext::scheduleIdleCacheExpiry() {
  if (m_backend != nullptr && !m_graphicsResetPending && !m_cacheExpiryTimer.active()) {
    m_cacheExpiryTimer.start(
        std::chrono::duration_cast<std::chrono::milliseconds>(kGpuCacheIdleExpiry + kCacheExpirySlack),
        [this] { expireIdleCaches(); }
    );
  }
}

void RenderContext::expireIdleCaches() {
  const auto now = std::chrono::steady_clock::now();
  if (!makeCurrentNoSurface()) {
    return;
  }
  m_textRenderer.evictUnusedBefore(now - kGpuCacheIdleExpiry);
  m_glyphRenderer.evictUnusedBefore(now - kGpuCacheIdleExpiry);
  m_idleCacheExpiry.emit(now - kGpuCacheIdleExpiry);
  m_backend->releaseUnusedLiveArt();
  if (m_lastLayerUse < now - kGpuCacheIdleExpiry) {
    m_backend->releaseLayer();
  }
  // Entries the last frame used expire later: one more wake-up, then the timer stays off until the next frame.
  const auto next = m_lastSceneDraw + kGpuCacheIdleExpiry + kCacheExpirySlack;
  if (next > now) {
    m_cacheExpiryTimer.start(std::chrono::ceil<std::chrono::milliseconds>(next - now), [this] { expireIdleCaches(); });
  } else {
    sys::releaseFreeHeap();
  }
}

bool RenderContext::makeCurrentNoSurface() {
  if (!ensureGl() || m_graphicsResetPending) {
    return false;
  }
  return m_backend->makeCurrentNoSurface();
}

void RenderContext::forgetLastTarget() {
  if (makeCurrentNoSurface()) {
    m_backend->forgetLastTarget();
  }
}

void RenderContext::renewContext() {
  if (makeCurrentNoSurface()) {
    m_backend->renewContext(*m_shared);
  }
}

void RenderContext::makeCurrentIfGlReady() {
  if (m_glState == GlState::Ready) {
    makeCurrentNoSurface();
  }
}

bool RenderContext::makeCurrent(RenderTarget& target) {
  return m_backend != nullptr && !m_graphicsResetPending && m_backend->makeCurrent(target);
}

bool RenderContext::readPixels(RenderTarget& target, std::span<std::uint8_t> rgba) {
  return m_backend != nullptr && !m_graphicsResetPending && m_backend->readPixels(target, rgba);
}

TextureId RenderContext::finishedOffscreenTexture(RenderTarget& target) {
  return m_backend != nullptr && !m_graphicsResetPending ? m_backend->finishedOffscreenTexture(target) : TextureId{};
}

TextureId RenderContext::renderStill(RenderTarget& still, RenderTarget& shown, Node& scene) {
  still.createOffscreen(*this);
  still.setContentScale(shown.contentScale());
  still.setLogicalSize(shown.logicalWidth(), shown.logicalHeight());
  still.resize(shown.bufferWidth(), shown.bufferHeight());
  const bool drawn = renderScene(still, &scene);
  // The still took the scene's pending damage, which `shown` has not drawn.
  shown.forgetPixels();
  return drawn ? finishedOffscreenTexture(still) : TextureId{};
}

std::optional<LoadedImageFile> RenderContext::renderToImage(Node& scene, int width, int height, float scale) {
  if (width <= 0 || height <= 0 || !ensureGl() || m_graphicsResetPending) {
    return std::nullopt;
  }
  RenderTarget target;
  target.createOffscreen(*this);
  target.setContentScale(scale);
  target.setLogicalSize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
  LoadedImageFile image{
      .width = static_cast<int>(std::lround(static_cast<float>(width) * scale)),
      .height = static_cast<int>(std::lround(static_cast<float>(height) * scale))
  };
  target.resize(static_cast<std::uint32_t>(image.width), static_cast<std::uint32_t>(image.height));
  scene.layout(target.renderer());
  image.rgba.resize(static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height) * 4);
  if (!renderScene(target, &scene) || !readPixels(target, image.rgba)) {
    return std::nullopt;
  }
  for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
    const unsigned alpha = image.rgba[i + 3];
    for (std::size_t c = i; alpha != 0 && alpha != 255 && c < i + 3; ++c) {
      image.rgba[c] = static_cast<std::uint8_t>(std::min((image.rgba[c] * 255U + alpha / 2) / alpha, 255U));
    }
  }
  return image;
}

void RenderContext::setTextFontFamily(std::string family) {
  if (family.empty()) {
    family = "sans-serif";
  }
  if (m_textFontFamily == family) {
    return;
  }
  makeCurrentIfGlReady();
  m_textFontFamily = std::move(family);
  m_textRenderer.setFontFamily(m_textFontFamily);
  ++m_textMetricsVersion;
}

void RenderContext::setTextScale(float scale) {
  makeCurrentIfGlReady();
  m_textRenderer.setTextScale(scale);
  m_textScale = scale;
  ++m_textMetricsVersion;
}

void RenderContext::setTextBaseDirection(bool rtl) {
  if (m_textBaseDirRtl == rtl) {
    return;
  }
  makeCurrentIfGlReady();
  m_textBaseDirRtl = rtl;
  m_textRenderer.setBaseDirection(rtl);
  ++m_textMetricsVersion;
}

void RenderContext::notifyFontConfigChanged() {
  m_textRenderer.notifyFontConfigChanged();
  ++m_textMetricsVersion;
}

bool RenderContext::renderScene(RenderTarget& target, Node* sceneRoot, const WallpaperMaskDrawParams* wallpaperMask) {
  if (m_backend == nullptr || m_graphicsResetPending) {
    return false;
  }
  const auto totalStart = std::chrono::steady_clock::now();
  // Sensitive text rasters from the previous frame: that frame is submitted, so their textures can go.
  m_textRenderer.releaseTransient();
  const auto sw = static_cast<float>(target.logicalWidth());
  const auto sh = static_cast<float>(target.logicalHeight());
  const auto bw = static_cast<float>(target.bufferWidth());
  const auto bh = static_cast<float>(target.bufferHeight());
  const DamageRect surfaceRect{0.0F, 0.0F, sw, sh};

  // A full repaint is needed when the buffer changed, GPU resources or glyphs were rebuilt, or the wallpaper mask
  // changed; an unchanged mask is redrawn inside each repainted rect.
  // ANDROMEDA_FULL_REDRAW turns damage tracking off, to rule it out when a surface shows stale pixels.
  static const bool forceFull = (std::getenv("ANDROMEDA_FULL_REDRAW") ? std::getenv("ANDROMEDA_FULL_REDRAW") : std::getenv("NOCTALIA_FULL_REDRAW")) != nullptr;
  target.syncContentRecoveryVersion(m_backend->contentRecoveryVersion());
  const bool damageReset = target.takeDamageReset();
  const bool maskChanged = target.takeWallpaperMaskChange(wallpaperMask);
  // Why this frame repaints everything (ANDROMEDA_PROFILE frame stats); the first reason found wins.
  const char* fullReason = forceFull ? "env"
      : damageReset                  ? "reset"
      : sceneRoot == nullptr         ? "no-root"
      : maskChanged                  ? "wallpaper-mask"
      : m_glyphTexturesDirty         ? "glyphs"
      : (m_gpuResourceVersion != 0 && sceneRoot->gpuResourceGeneration() != m_gpuResourceVersion) ? "gpu-reset"
                                     : nullptr;
  bool full = fullReason != nullptr;
  DamageRegion damage;
  if (sceneRoot != nullptr) {
    damage = sceneRoot->takePendingDamage();
    // A frame that starts from no pixels paints the clean nodes too (a held first frame), so all of them are recorded.
    if (!collectDamage(sceneRoot, Mat3::identity(), damageReset, std::nullopt, damage) && !full) {
      full = true;
      fullReason = "render-proxy";
    }
  }
  damage.clipTo(surfaceRect);
  if (!full && damage.empty()) {
    return false;
  }

  if (!m_backend->beginFrame(target)) {
    // Collected damage is lost with this frame: make the next one a full repaint.
    target.forgetPixels();
    return false;
  }
  const float renderScale = target.contentScale();
  std::optional<DamageRegion> repaint;
  const int bufferAge = target.takeSpare() ? 1 : m_backend->bufferAge(target);
  if (bufferAge <= 0) {
    target.countNewBuffer();
  }
  if (!full) {
    repaint = target.damageHistory().regionFor(bufferAge, damage);
    if (!repaint) {
      fullReason = "buffer-age";
    }
  }
  if (full) {
    damage.clear();
    damage.add(surfaceRect);
  }
  target.damageHistory().push(damage);

  if (sceneRoot != nullptr
      && m_gpuResourceVersion != 0
      && sceneRoot->gpuResourceGeneration() != m_gpuResourceVersion) {
    sceneRoot->invalidateGpuResources(target.renderer(), m_gpuResourceVersion);
  }

  if (m_glyphTexturesDirty) {
    m_textRenderer.invalidateGlyphTextures();
    m_glyphRenderer.invalidateGlyphTextures();
    m_glyphTexturesDirty = false;
  }

  const auto drawStart = std::chrono::steady_clock::now();
  m_statDrawn = 0;
  m_statCulled = 0;
  const float sx = sw > 0.0F ? bw / sw : 1.0F;
  const float sy = sh > 0.0F ? bh / sh : 1.0F;
  // What this frame changes on screen: repainting an older buffer covers more, but the compositor has those pixels.
  const DamageRegion changed = full ? DamageRegion{} : damage.toBufferPixels(sx, sy);
  {
    UiPhaseScope renderPhase(UiPhase::Render);
    if (!repaint) {
      drawWhole(target, sceneRoot, wallpaperMask);
    } else {
      const DamageRegion pixels = repaint->toBufferPixels(sx, sy);
      DamageRect bounds;
      m_passCount = 0;
      m_backend->setBlendMode(RenderBlendMode::PremultipliedAlpha);
      for (const DamageRect& buffer : pixels.rects()) {
        const RenderScissor scissor{
            .x = static_cast<std::int32_t>(buffer.x0),
            .y = static_cast<std::int32_t>(bh - buffer.y1),
            .width = static_cast<std::int32_t>(buffer.x1 - buffer.x0),
            .height = static_cast<std::int32_t>(buffer.y1 - buffer.y0),
        };
        const DamageRect logical{buffer.x0 / sx, buffer.y0 / sy, buffer.x1 / sx, buffer.y1 / sy};
        m_passes[m_passCount++] = {.scissor = scissor, .logical = logical};
        bounds = uniteRects(bounds, logical);
      }
      if (sceneRoot != nullptr) {
        findOccluders(sceneRoot, Mat3::identity(), 1.0F, bounds, 0);
      }
      // An occluder paints every pixel of its pass opaque; a pass whose occluder does not draw is cleared below.
      for (std::size_t i = 0; i < m_passCount; ++i) {
        if (m_passes[i].occluder == nullptr) {
          m_backend->setScissor(m_passes[i].scissor);
          m_backend->erase(sw, sh);
        }
      }
      renderNode(
          renderScale, sceneRoot, Mat3::identity(), 1.0F, sw, sh, bw, bh, bounds.x0, bounds.y0, bounds.x1, bounds.y1,
          true, false, false
      );
      // A pass whose occluder did not draw (culled, clipped out) drew nothing: draw it again in full.
      const auto drawnPasses = m_passes;
      const std::size_t passCount = m_passCount;
      m_passCount = 0;
      for (std::size_t i = 0; i < passCount; ++i) {
        if (drawnPasses[i].occluder != nullptr && !drawnPasses[i].occluderReached) {
          m_passes[m_passCount] = drawnPasses[i];
          m_passes[m_passCount++].occluder = nullptr;
        }
      }
      if (m_passCount > 0) {
        kLog.debug("occluder not drawn: {} passes drawn again", m_passCount);
        for (std::size_t i = 0; i < m_passCount; ++i) {
          m_backend->setScissor(m_passes[i].scissor);
          m_backend->erase(sw, sh);
        }
        renderNode(
            renderScale, sceneRoot, Mat3::identity(), 1.0F, sw, sh, bw, bh, bounds.x0, bounds.y0, bounds.x1,
            bounds.y1, true, false, false
        );
      }
      m_passes = drawnPasses;
      m_passCount = passCount;
      // The mask cuts the repainted pixels only; pixels outside the passes keep their earlier cut.
      if (wallpaperMask != nullptr && wallpaperMask->texture != 0) {
        m_backend->setBlendMode(RenderBlendMode::DestinationOut);
        for (std::size_t i = 0; i < m_passCount; ++i) {
          m_backend->setScissor(m_passes[i].scissor);
          m_backend->drawWallpaperMask(*wallpaperMask);
        }
      }
      m_passCount = 0;
    }
  }
  float ms = elapsedSince(drawStart);
  logSlowRenderOperation(
      ms, "scene draw took {:.1F}ms ({}x{} logical, {}x{} buffer)", ms, target.logicalWidth(), target.logicalHeight(),
      target.bufferWidth(), target.bufferHeight()
  );

  // Drained every frame so a profiled frame shows only its own merged draws.
  const RenderBackend::BatchStats batch = m_backend->takeBatchStats();
  if (noctalia::profiling::enabled()) {
    float area = 0.0F;
    for (const DamageRect& r : repaint ? repaint->rects() : damage.rects()) {
      area += r.area();
    }
    kLog.info(
        "frame-stats {}x{} age={} rects={} full={} area={:.0F}% drawn={} culled={} batched={}/{} painted={:.2F}x "
        "draw_ms={:.3F}",
        target.logicalWidth(), target.logicalHeight(), bufferAge, repaint ? repaint->rects().size() : std::size_t{0},
        fullReason != nullptr ? fullReason : "-", sw * sh > 0.0F ? area * 100.0F / (sw * sh) : 0.0F, m_statDrawn,
        m_statCulled, batch.items, batch.draws, area > 0.0F ? batch.painted / area : 0.0F, ms
    );
  }
  // GPU caches drop what no frame drew for this long, not only what the LRU caps push out (GTK GSK).
  m_lastSceneDraw = std::chrono::steady_clock::now();
  m_textRenderer.evictUnusedBefore(m_lastSceneDraw - kGpuCacheIdleExpiry);
  m_glyphRenderer.evictUnusedBefore(m_lastSceneDraw - kGpuCacheIdleExpiry);
  scheduleIdleCacheExpiry();
  const bool presented = m_backend->endFrame(target, changed.rects());
  if (!presented) {
    target.forgetPixels();
  }
  const RenderGraphicsResetStatus resetStatus = m_backend->graphicsResetStatus();
  ms = elapsedSince(totalStart);
  logSlowRenderOperation(ms, "renderScene took {:.1F}ms total", ms);
  if (resetStatus != RenderGraphicsResetStatus::NoError) {
    handleGraphicsReset(resetStatus);
  }
  return presented;
}

void RenderContext::drawWhole(RenderTarget& target, Node* sceneRoot, const WallpaperMaskDrawParams* wallpaperMask) {
  const auto sw = static_cast<float>(target.logicalWidth());
  const auto sh = static_cast<float>(target.logicalHeight());
  m_backend->clear(rgba(0.0F, 0.0F, 0.0F, 0.0F));
  if (sceneRoot != nullptr) {
    renderNode(
        target.contentScale(), sceneRoot, Mat3::identity(), 1.0F, sw, sh, static_cast<float>(target.bufferWidth()),
        static_cast<float>(target.bufferHeight()), 0.0F, 0.0F, sw, sh, false, false, false
    );
  }
  if (wallpaperMask != nullptr && wallpaperMask->texture != 0) {
    m_backend->disableScissor();
    m_backend->setBlendMode(RenderBlendMode::DestinationOut);
    m_backend->drawWallpaperMask(*wallpaperMask);
  }
}

void RenderContext::drawSpare(RenderTarget& target, Node& sceneRoot, const WallpaperMaskDrawParams* wallpaperMask) {
  if (m_backend == nullptr || m_graphicsResetPending || m_glyphTexturesDirty || target.pixelsForgotten()
      || target.contentRecoveryVersion() != m_backend->contentRecoveryVersion() || target.hasSpare()
      || sceneRoot.paintDirty() || sceneRoot.layoutDirty() || !m_backend->beginFrame(target)) {
    return;
  }
  if (m_backend->bufferAge(target) > 0) {
    return;
  }
  {
    UiPhaseScope renderPhase(UiPhase::Render);
    drawWhole(target, &sceneRoot, wallpaperMask);
  }
  m_backend->submitDraws();
  target.keepSpare();
}

TextMetrics RenderContext::measureTextScaled(
    float scale, std::string_view text, float fontSize, const TextFont& font, float maxWidth, int maxLines,
    TextAlign align, TextEllipsize ellipsize, bool useMarkup
) {
  auto m = m_textRenderer.measure(scale, text, fontSize, font, maxWidth, maxLines, align, ellipsize, useMarkup);
  return TextMetrics{
      .width = m.width,
      .left = m.left,
      .right = m.right,
      .top = m.top,
      .bottom = m.bottom,
      .inkTop = m.inkTop,
      .inkBottom = m.inkBottom,
      .inkLeft = m.inkLeft,
      .inkRight = m.inkRight,
      .lineCount = m.lineCount,
      .alignOffsetX = m.alignOffsetX,
      .ellipsized = m.ellipsized
  };
}

TextMetrics RenderContext::measureFontScaled(float scale, float fontSize, const TextFont& font, bool capitals) {
  auto m = m_textRenderer.measureFont(scale, fontSize, font, capitals);
  return TextMetrics{
      .width = m.width,
      .left = m.left,
      .right = m.right,
      .top = m.top,
      .bottom = m.bottom,
      .inkTop = m.inkTop,
      .inkBottom = m.inkBottom,
      .inkLeft = m.inkLeft,
      .inkRight = m.inkRight,
      .capHeight = m.capHeight
  };
}

void RenderContext::measureTextCursorStopsScaled(
    float scale, std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets,
    std::vector<float>& outStops, const TextFont& font
) {
  m_textRenderer.measureCursorStops(scale, text, fontSize, byteOffsets, outStops, font);
}

void RenderContext::measureTextCursorStopsWrappedScaled(
    float scale, std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets, float maxWidth,
    std::vector<TextCursorStop>& outStops, const TextFont& font
) {
  m_textRenderer.measureCursorStopsWrapped(scale, text, fontSize, byteOffsets, maxWidth, outStops, font);
}

void RenderContext::measureTextCharSpansScaled(
    float scale, std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets,
    std::vector<TextCharSpan>& outSpans, const TextFont& font
) {
  m_textRenderer.measureCharSpans(scale, text, fontSize, byteOffsets, outSpans, font);
}

TextMetrics RenderContext::measureGlyphScaled(float scale, char32_t codepoint, float fontSize) {
  auto m = m_glyphRenderer.measureGlyph(scale, codepoint, fontSize);
  return TextMetrics{
      .width = m.width,
      .left = m.left,
      .right = m.right,
      .top = m.top,
      .bottom = m.bottom,
      .inkTop = m.top,
      .inkBottom = m.bottom,
      .inkLeft = m.left,
      .inkRight = m.right
  };
}

void RenderContext::releaseUnusedCaches() {
  if (makeCurrentNoSurface()) {
    const auto now = std::chrono::steady_clock::now();
    m_textRenderer.evictUnusedBefore(now);
    m_glyphRenderer.evictUnusedBefore(now);
    BoundedCacheList::releaseUnderPressure();
    m_backend->releaseUnusedLiveArt();
  }
  m_textRenderer.releaseLayouts();
  m_unusedCacheRelease.emit();
}

TextureManager& RenderContext::textureManager() {
  makeCurrentNoSurface();
  return m_backend->textureManager();
}

void RenderContext::invalidateGpuResourcesNextFrame() noexcept {
  ++m_gpuResourceVersion;
  m_glyphTexturesDirty = true;
}

void RenderContext::handleGraphicsReset(RenderGraphicsResetStatus status) {
  if (m_graphicsResetPending) {
    return;
  }
  m_graphicsResetPending = true;
  m_shared->reportGraphicsReset(status, "render");
}

// Paint order as renderNode: own draw, then children. A later cover replaces an earlier one, so each pass keeps the
// topmost. A pass that reaches outside an ancestor's rounded clip is blocked: the clip cuts the cover's corners.
void RenderContext::findOccluders(const Node* node, const Mat3& parentTransform, float parentOpacity, DamageRect clip,
                                  std::uint32_t blockedPasses) {
  if (!node->visible() || node->paintDelegated() || node->type() == NodeType::RenderProxy) {
    return;
  }
  const Mat3 world = parentTransform * node->localTransform();
  const float opacity = parentOpacity * node->opacity();
  if (opacity <= 0.0F) {
    return;
  }
  DamageRect bounds;
  Node::transformedBounds(node, world, bounds.x0, bounds.y0, bounds.x1, bounds.y1);
  for (std::size_t i = 0; i < m_passCount; ++i) {
    const DamageRect& area = m_passes[i].logical;
    if ((blockedPasses & (1U << i)) == 0 && clip.contains(area) && coversOpaque(node, world, opacity, bounds, area)) {
      m_passes[i].occluder = node;
    }
  }
  if (node->clipChildren()) {
    const DamageRect box = node->clipBounds(world);
    clip = {std::max(clip.x0, box.x0), std::max(clip.y0, box.y0), std::min(clip.x1, box.x1), std::min(clip.y1, box.y1)};
    if (clip.empty()) {
      return;
    }
  }
  if (const std::optional<Radii>& round = node->childClip(); round) {
    // A mirrored clip has its corners elsewhere, and outside the box the clip shows nothing of a cover.
    const bool upright = world.m[1] == 0.0F && world.m[3] == 0.0F && world.m[0] > 0.0F && world.m[4] > 0.0F;
    const float scale = std::max(world.m[0], world.m[4]);
    for (std::size_t i = 0; i < m_passCount; ++i) {
      const DamageRect& area = m_passes[i].logical;
      if (!upright || !bounds.contains(area) || reachesOutsideCorners(bounds, *round, scale, 0.0F, area)) {
        blockedPasses |= 1U << i;
      }
    }
  }
  if (node->fadesChildren()) {
    return; // faded children are not opaque
  }
  // The clip only shrinks and blocked passes only grow below here: with no open pass left, no descendant can occlude.
  bool open = false;
  for (std::size_t i = 0; i < m_passCount && !open; ++i) {
    open = (blockedPasses & (1U << i)) == 0 && clip.contains(m_passes[i].logical);
  }
  if (!open) {
    return;
  }
  forEachChildInPaintOrder(node, [&](const Node* child) { findOccluders(child, world, opacity, clip, blockedPasses); });
}

void RenderContext::renderNode(
    float renderScale, const Node* node, const Mat3& parentTransform, float parentOpacity, float sw, float sh, float bw,
    float bh, float clipLeft, float clipTop, float clipRight, float clipBottom, bool hasClip, bool ignoreNodeOpacity,
    bool parentPaintContained
) {
  if (!node->visible() || (node->paintDelegated() && !ignoreNodeOpacity)) {
    return;
  }

  const float effectiveOpacity = ignoreNodeOpacity ? parentOpacity : parentOpacity * node->opacity();
  // It adds no damage either (collectDamage).
  if (effectiveOpacity <= 0.0F) {
    return;
  }
  const Mat3 worldTransform = parentTransform * node->localTransform();
  float boundsLeft = 0.0F;
  float boundsTop = 0.0F;
  float boundsRight = 0.0F;
  float boundsBottom = 0.0F;
  Node::transformedBounds(node, worldTransform, boundsLeft, boundsTop, boundsRight, boundsBottom);

  const bool paintContained = parentPaintContained || node->paintContained();
  const auto boundsMiss = [&](const DamageRect& r) {
    return boundsRight + kPaintCullSlack <= r.x0
        || boundsLeft - kPaintCullSlack >= r.x1
        || boundsBottom + kPaintCullSlack <= r.y0
        || boundsTop - kPaintCullSlack >= r.y1;
  };
  const DamageRect clip{clipLeft, clipTop, clipRight, clipBottom};
  const std::span<const RepaintPass> passes{m_passes.data(), m_passCount};
  if (paintContained
      && hasClip
      && node->type() != NodeType::RenderProxy
      && node->width() > 0.0F
      && node->height() > 0.0F
      && (boundsMiss(clip) || (m_passCount > 0 && std::ranges::all_of(passes, boundsMiss, &RepaintPass::logical)))) {
    ++m_statCulled;
    return;
  }

  if (node->type() == NodeType::RenderProxy) {
    ++m_statDrawn;
    const auto* proxy = static_cast<const RenderProxyNode*>(node);
    const Node* source = proxy->source();
    bool sourceContainsProxy = false;
    for (const Node* current = node; current != nullptr; current = current->parent()) {
      if (current == source) {
        sourceContainsProxy = true;
        break;
      }
    }
    if (source != nullptr && !sourceContainsProxy) {
      const Mat3 sourceParent = worldTransform * Mat3::translation(-source->x(), -source->y());
      renderNode(
          renderScale, source, sourceParent, effectiveOpacity, sw, sh, bw, bh, clipLeft, clipTop, clipRight, clipBottom,
          hasClip, true, false
      );
    }
    return;
  }

  float childClipLeft = clipLeft;
  float childClipTop = clipTop;
  float childClipRight = clipRight;
  float childClipBottom = clipBottom;
  bool childHasClip = hasClip;

  if (node->clipChildren()) {
    const DamageRect box = node->clipBounds(worldTransform);
    childClipLeft = hasClip ? std::max(childClipLeft, box.x0) : box.x0;
    childClipTop = hasClip ? std::max(childClipTop, box.y0) : box.y0;
    childClipRight = hasClip ? std::min(childClipRight, box.x1) : box.x1;
    childClipBottom = hasClip ? std::min(childClipBottom, box.y1) : box.y1;
    childHasClip = true;
  }
  const bool childrenClipped = childHasClip && (childClipRight <= childClipLeft || childClipBottom <= childClipTop);

  // The node's own draw is skipped where it misses the clip; its children may still reach it. Same bounds as damage.
  const std::optional<DamageRect> paint = node->type() != NodeType::Base && hasClip
      ? paintBounds(node, worldTransform)
      : std::nullopt;
  const auto drawSelf = [&](std::uint8_t gridPhases) {
    if (node->type() == NodeType::Base) {
      return;
    }
    const auto reaches = [&](const DamageRect& r) {
      return paint && paint->overlaps(r);
    };
    const auto draw = [&](const DamageRect& area) {
      drawNodeSelf(renderScale, node, worldTransform, effectiveOpacity, sw, sh, bw, bh, area, gridPhases);
    };
    // Every draw of the grid's cells uploads all rows in its area.
    const bool splitRows = node->type() != NodeType::TerminalGrid || gridPhases == kTerminalGridFill;
    bool drawn = false;
    if (!hasClip) {
      m_backend->disableScissor();
      useOpenClips(~0U, sw, sh);
      draw({0.0F, 0.0F, sw, sh});
      drawn = true;
    } else if (reaches(clip)) {
      const RenderScissor clipScissor = scissorForClip(sw, sh, bw, bh, clipLeft, clipTop, clipRight, clipBottom);
      if (m_passCount == 0) {
        drawClipped(clipScissor, intersectRects(*paint, clip), splitRows, sw, sh, bh, [&] { draw(clip); });
        drawn = true;
      }
      for (std::size_t i = 0; i < m_passCount; ++i) {
        RepaintPass& pass = m_passes[i];
        if (pass.occluder != nullptr && !pass.occluderReached) {
          if (pass.occluder != node) {
            continue;
          }
          pass.occluderReached = true;
        }
        const RenderScissor scissor = intersectScissors(clipScissor, pass.scissor);
        if (!reaches(pass.logical) || scissor.width <= 0 || scissor.height <= 0) {
          continue;
        }
        const DamageRect area = intersectRects(clip, pass.logical);
        drawClipped(scissor, intersectRects(*paint, area), splitRows, sw, sh, bh, [&] { draw(area); });
        drawn = true;
      }
    }
    if ((gridPhases & kTerminalGridText) != 0) {
      ++(drawn ? m_statDrawn : m_statCulled);
    }
  };
  const auto drawChildren = [&](int minZ, int maxZ) {
    if (childrenClipped) {
      return;
    }
    forEachChildInPaintOrder(node, [&](const Node* child) {
      if (child->zIndex() < minZ || child->zIndex() > maxZ) {
        return;
      }
      renderNode(
          renderScale, child, worldTransform, effectiveOpacity, sw, sh, bw, bh, childClipLeft, childClipTop,
          childClipRight, childClipBottom, childHasClip, false, paintContained
      );
    });
  };

  constexpr int kMinZ = std::numeric_limits<int>::min();
  constexpr int kMaxZ = std::numeric_limits<int>::max();
  if (node->type() == NodeType::TerminalGrid) {
    const bool layered = std::ranges::any_of(node->children(), [](const auto& child) {
      return child->zIndex() <= TerminalGridNode::kBelowTextZ && paints(child.get());
    });
    if (!layered) {
      drawSelf(kTerminalGridAll);
      drawChildren(kMinZ, kMaxZ);
      return;
    }
    drawSelf(kTerminalGridFill);
    drawChildren(kMinZ, TerminalGridNode::kBelowBackgroundZ);
    drawSelf(kTerminalGridBackgrounds);
    drawChildren(TerminalGridNode::kBelowBackgroundZ + 1, TerminalGridNode::kBelowTextZ);
    drawSelf(kTerminalGridText);
    drawChildren(TerminalGridNode::kBelowTextZ + 1, kMaxZ);
    return;
  }
  if (node != m_layerNode) {
    drawSelf(kTerminalGridAll);
  }
  if (!m_inLayer
      && !childrenClipped
      && node->fadesChildren()
      && renderFadedChildren(
          renderScale, node, parentTransform, worldTransform, parentOpacity, ignoreNodeOpacity, parentPaintContained,
          sw, sh, bw, bh, DamageRect{childClipLeft, childClipTop, childClipRight, childClipBottom}
      )) {
    return;
  }
  const std::optional<Radii>& roundClip = node->childClip();
  // Where no repaint pass reaches outside a corner arc, the scissor already gives the rounded clip.
  const auto passesReachCorners = [&] {
    const Mat3& m = worldTransform;
    if (m_passCount == 0 || m.m[1] != 0.0F || m.m[3] != 0.0F || m.m[0] <= 0.0F || m.m[4] <= 0.0F) {
      return true;
    }
    const float scale = std::max(m.m[0], m.m[4]);
    const DamageRect box{boundsLeft, boundsTop, boundsRight, boundsBottom};
    return std::ranges::any_of(passes, [&](const RepaintPass& pass) {
      return reachesOutsideCorners(box, *roundClip, scale, 0.0F, pass.logical);
    });
  };
  const bool rounded = roundClip && !childrenClipped
                       && (roundClip->tl > 0.0F || roundClip->tr > 0.0F || roundClip->br > 0.0F || roundClip->bl > 0.0F)
                       && passesReachCorners();
  if (!rounded) {
    drawChildren(kMinZ, kMaxZ);
    return;
  }
  OpenClip open{
      .shape = {.width = node->width(), .height = node->height(), .radii = *roundClip, .transform = worldTransform}
  };
  if (const auto& m = worldTransform.m; m[1] == 0.0F && m[3] == 0.0F && m[0] > 0.0F && m[4] > 0.0F) {
    // The straight sides cut whole pixels: away from the corners the scissor alone gives the clip.
    const float sx = bw / sw;
    const float sy = bh / sh;
    open.box = {
        std::floor(boundsLeft * sx) / sx, sh - std::ceil((sh - boundsTop) * sy) / sy, std::ceil(boundsRight * sx) / sx,
        sh - std::floor((sh - boundsBottom) * sy) / sy
    };
    open.scale = std::max(m[0], m[4]);
    open.shape.width = (open.box.x1 - open.box.x0) / m[0];
    open.shape.height = (open.box.y1 - open.box.y0) / m[4];
    open.shape.transform.m[6] = open.box.x0;
    open.shape.transform.m[7] = open.box.y0;
    const auto rows = [&](float radius) {
      const float reach = radius * open.scale * (1.0F + 0.88F * static_cast<float>(Tokens::radiusSmoothing));
      return radius > 0.0F ? std::min(reach, (open.box.y1 - open.box.y0) / 2.0F) + 1.0F / sy : 0.0F;
    };
    open.topRows = rows(std::max(roundClip->tl, roundClip->tr));
    open.bottomRows = rows(std::max(roundClip->bl, roundClip->br));
    open.upright = true;
  }
  m_openClips.push_back(open);
  drawChildren(kMinZ, kMaxZ);
  m_openClips.pop_back();
}

void RenderContext::useOpenClips(std::uint32_t mask, float sw, float sh) {
  m_usedClips.clear();
  for (std::size_t i = 0; i < m_openClips.size(); ++i) {
    if (i >= 32 || (mask & (1U << i)) != 0) {
      m_usedClips.push_back(m_openClips[i].shape);
    }
  }
  m_backend->setRoundedClips(sw, sh, m_usedClips);
}

template <typename Draw>
void RenderContext::drawClipped(
    const RenderScissor& scissor, const DamageRect& area, bool splitRows, float sw, float sh, float bh, const Draw& draw
) {
  struct Band {
    std::int32_t y0 = 0; // GL rows
    std::int32_t y1 = 0;
    std::uint32_t clip = 0;
  };
  constexpr std::size_t kMaxBands = 8;
  // Fewer rows without a corner than this are not worth two more draws.
  constexpr std::int32_t kMinPlainRows = 64;
  std::array<Band, kMaxBands> bands;
  std::size_t bandCount = 0;
  std::uint32_t everyRow = 0;
  std::uint32_t used = 0;
  const float sy = sh > 0.0F ? bh / sh : 1.0F;
  for (std::size_t i = 0; i < std::min<std::size_t>(m_openClips.size(), 32); ++i) {
    const OpenClip& open = m_openClips[i];
    const std::uint32_t bit = 1U << i;
    if (!open.upright) {
      everyRow |= bit;
      continue;
    }
    const auto addBand = [&](float y0, float y1) {
      const DamageRect rows{area.x0, std::max(area.y0, y0), area.x1, std::min(area.y1, y1)};
      if (rows.empty() || !reachesOutsideCorners(open.box, open.shape.radii, open.scale, 0.0F, rows)) {
        return;
      }
      used |= bit;
      if (bandCount == kMaxBands) {
        splitRows = false;
        return;
      }
      bands[bandCount++] = {
          .y0 = static_cast<std::int32_t>(std::floor((sh - y1) * sy)),
          .y1 = static_cast<std::int32_t>(std::ceil((sh - y0) * sy)),
          .clip = bit
      };
    };
    addBand(open.box.y0, open.box.y0 + open.topRows);
    addBand(open.box.y1 - open.bottomRows, open.box.y1);
  }
  const auto drawRows = [&](std::int32_t y0, std::int32_t y1, std::uint32_t clips) {
    m_backend->setScissor({.x = scissor.x, .y = y0, .width = scissor.width, .height = y1 - y0});
    useOpenClips(clips, sw, sh);
    draw();
  };
  const std::int32_t first = scissor.y;
  const std::int32_t last = scissor.y + scissor.height;
  if (bandCount == 0 || !splitRows) {
    drawRows(first, last, used | everyRow);
    return;
  }
  std::array<std::int32_t, 2 * kMaxBands + 2> cuts;
  std::size_t cutCount = 0;
  cuts[cutCount++] = first;
  cuts[cutCount++] = last;
  for (std::size_t i = 0; i < bandCount; ++i) {
    cuts[cutCount++] = std::clamp(bands[i].y0, first, last);
    cuts[cutCount++] = std::clamp(bands[i].y1, first, last);
  }
  std::sort(cuts.begin(), cuts.begin() + static_cast<std::ptrdiff_t>(cutCount));
  const auto clipsAt = [&](std::int32_t row) {
    std::uint32_t clips = 0;
    for (std::size_t i = 0; i < bandCount; ++i) {
      clips |= bands[i].y0 <= row && row < bands[i].y1 ? bands[i].clip : 0U;
    }
    return clips;
  };
  const auto paintedFirst = static_cast<std::int32_t>(std::floor((sh - area.y1) * sy));
  const auto paintedLast = static_cast<std::int32_t>(std::ceil((sh - area.y0) * sy));
  const auto paintedRows = [&](std::size_t i) {
    return std::min(cuts[i + 1], paintedLast) - std::max(cuts[i], paintedFirst);
  };
  std::int32_t plainRows = 0;
  for (std::size_t i = 0; i + 1 < cutCount; ++i) {
    plainRows += clipsAt(cuts[i]) == 0 ? std::max(paintedRows(i), 0) : 0;
  }
  if (plainRows < kMinPlainRows) {
    drawRows(first, last, used | everyRow);
    return;
  }
  for (std::size_t i = 0; i + 1 < cutCount; ++i) {
    if (cuts[i] < cuts[i + 1] && paintedRows(i) > 0) {
      drawRows(cuts[i], cuts[i + 1], clipsAt(cuts[i]) | everyRow);
    }
  }
}

bool RenderContext::renderFadedChildren(
    float renderScale, const Node* node, const Mat3& parentTransform, const Mat3& worldTransform, float parentOpacity,
    bool ignoreNodeOpacity, bool parentPaintContained, float sw, float sh, float bw, float bh,
    const DamageRect& childClip
) {
  if (worldTransform.m[1] != 0.0F || worldTransform.m[3] != 0.0F || node->type() == NodeType::TerminalGrid
      || sw <= 0.0F || sh <= 0.0F) {
    return false;
  }
  const float sx = bw / sw;
  const float sy = bh / sh;
  const auto bufferW = static_cast<std::int32_t>(std::ceil(bw));
  const auto bufferH = static_cast<std::int32_t>(std::ceil(bh));
  // An even origin in GL rows and columns keeps the layer's 2x2 derivative quads on the target's, so antialiased edges
  // match a draw straight into the target.
  std::int32_t x0 = std::clamp(static_cast<std::int32_t>(std::floor(childClip.x0 * sx)), 0, bufferW);
  const std::int32_t x1 = std::clamp(static_cast<std::int32_t>(std::ceil(childClip.x1 * sx)), 0, bufferW);
  const std::int32_t y0 = std::clamp(static_cast<std::int32_t>(std::floor(childClip.y0 * sy)), 0, bufferH);
  std::int32_t y1 = std::clamp(static_cast<std::int32_t>(std::ceil(childClip.y1 * sy)), 0, bufferH);
  x0 -= x0 % 2;
  y1 += (bufferH - y1) % 2;
  if (x1 <= x0 || y1 <= y0) {
    return true;
  }
  const auto layerW = static_cast<std::uint32_t>(x1 - x0);
  const auto layerH = static_cast<std::uint32_t>(y1 - y0);
  const float originX = static_cast<float>(x0) / sx;
  const float originY = static_cast<float>(y0) / sy;
  const float layerSw = static_cast<float>(layerW) / sx;
  const float layerSh = static_cast<float>(layerH) / sy;

  // Passes whose occluder paints later skip this subtree, as in drawSelf. The rest move into layer space.
  const RenderScissor clipScissor = scissorForClip(sw, sh, bw, bh, childClip.x0, childClip.y0, childClip.x1, childClip.y1);
  std::array<RenderScissor, DamageRegion::kMaxRects> composite{};
  std::array<RepaintPass, DamageRegion::kMaxRects> inner{};
  std::size_t count = 0;
  for (std::size_t i = 0; i < m_passCount; ++i) {
    const RepaintPass& pass = m_passes[i];
    if (pass.occluder != nullptr && !pass.occluderReached) {
      continue;
    }
    const RenderScissor s = intersectScissors(clipScissor, pass.scissor);
    if (s.width <= 0 || s.height <= 0) {
      continue;
    }
    const DamageRect logical{
        std::max(pass.logical.x0, childClip.x0) - originX, std::max(pass.logical.y0, childClip.y0) - originY,
        std::min(pass.logical.x1, childClip.x1) - originX, std::min(pass.logical.y1, childClip.y1) - originY
    };
    composite[count] = s;
    inner[count] = {.scissor = {.x = s.x - x0, .y = s.y - (bufferH - y1), .width = s.width, .height = s.height},
                    .logical = logical};
    ++count;
  }
  if (m_passCount > 0 && count == 0) {
    return true;
  }
  if (m_passCount == 0) {
    composite[count++] = clipScissor;
  }

  const std::optional<RenderLayer> layer = m_backend->beginLayer(layerW, layerH);  if (!layer) {
    return false;
  }
  m_lastLayerUse = std::chrono::steady_clock::now();
  const auto outerPasses = m_passes;
  const std::size_t outerPassCount = m_passCount;
  auto outerClips = std::exchange(m_openClips, {});
  m_passes = inner;
  m_passCount = outerPassCount == 0 ? 0 : count;
  m_inLayer = true;
  m_layerNode = node;
  renderNode(
      renderScale, node, Mat3::translation(-originX, -originY) * parentTransform, parentOpacity, layerSw, layerSh,
      static_cast<float>(layerW), static_cast<float>(layerH), 0.0F, 0.0F, layerSw, layerSh, true, ignoreNodeOpacity,
      parentPaintContained
  );
  m_layerNode = nullptr;
  m_inLayer = false;
  m_passes = outerPasses;
  m_passCount = outerPassCount;
  m_openClips = std::move(outerClips);
  m_backend->endLayer();

  const DamageRect box = node->clipBounds(worldTransform);
  const bool horizontal = node->edgeFadeHorizontal();
  const float scale = std::abs(worldTransform.m[horizontal ? 0 : 4]);
  const float start = horizontal ? box.x0 - originX : box.y0 - originY;
  const float end = horizontal ? box.x1 - originX : box.y1 - originY;
  RenderImageDraw draw;
  draw.texture = layer->texture;
  draw.surfaceWidth = sw;
  draw.surfaceHeight = sh;
  draw.width = layerSw;
  draw.height = layerSh;
  draw.transform = Mat3::translation(originX, originY);
  draw.premultiplied = true;
  const float texW = static_cast<float>(layer->textureWidth);
  const float texH = static_cast<float>(layer->textureHeight);
  // The layer's first row is the bottom of the content: sample it upside down.
  draw.uvRect = {0.0F, static_cast<float>(layerH) / texH, static_cast<float>(layerW) / texW,
                 -static_cast<float>(layerH) / texH};
  draw.fade = {.stops = {start, start + node->edgeFadeStart() * scale, end - node->edgeFadeEnd() * scale, end},
               .horizontal = horizontal};
  for (std::size_t i = 0; i < count; ++i) {
    const RenderScissor& s = composite[i];
    const DamageRect area{
        static_cast<float>(s.x) / sx, sh - static_cast<float>(s.y + s.height) / sy,
        static_cast<float>(s.x + s.width) / sx, sh - static_cast<float>(s.y) / sy
    };
    drawClipped(s, area, true, sw, sh, bh, [&] { m_backend->drawImage(draw); });
  }
  return true;
}

void RenderContext::drawNodeSelf(
    float renderScale, const Node* node, const Mat3& worldTransform, float effectiveOpacity, float sw, float sh, float bw,
    float bh, const DamageRect& area, std::uint8_t gridPhases
) {
  switch (node->type()) {
  case NodeType::Rect: {
    const auto* rect = static_cast<const RectNode*>(node);
    auto style = rect->style();
    style.fill.a *= effectiveOpacity;
    style.border.a *= effectiveOpacity;
    for (auto& stop : style.gradientStops) {
      stop.color.a *= effectiveOpacity;
    }
    m_backend->drawRect(sw, sh, node->width(), node->height(), style, worldTransform);
    break;
  }
  case NodeType::Text: {
    const auto* text = static_cast<const TextNode*>(node);
    if (!text->text().empty()) {
      m_textRenderer.setCaching(!text->sensitive());
      const TextFont& font = text->font();
      if (text->hasShadow()) {
        auto shadowColor = text->shadowColor();
        shadowColor.a *= effectiveOpacity;
        const Mat3 shadowTransform = worldTransform * Mat3::translation(text->shadowOffsetX(), text->shadowOffsetY());
        m_textRenderer.draw(
            renderScale, sw, sh, 0.0F, 0.0F, text->text(), text->fontSize(), shadowColor, shadowTransform, font,
            text->maxWidth(), text->maxLines(), text->textAlign(), text->ellipsize(), text->useMarkup(),
            text->shadowBlur()
        );
      }
      auto color = text->color();
      color.a *= effectiveOpacity;
      m_textRenderer.draw(
          renderScale, sw, sh, 0.0F, 0.0F, text->text(), text->fontSize(), color, worldTransform, font,
          text->maxWidth(), text->maxLines(), text->textAlign(), text->ellipsize(), text->useMarkup()
      );
      m_textRenderer.setCaching(true);
    }
    break;
  }
  case NodeType::Image: {
    const auto* img = static_cast<const ImageNode*>(node);
    if (img->textureId() != 0) {
      Mat3 imageTransform = worldTransform;
      snapOriginToPixels(imageTransform, renderScale, img->sliding());
      m_backend->drawImage(
          RenderImageDraw{
              .texture = img->textureId(),
              .surfaceWidth = sw,
              .surfaceHeight = sh,
              .width = node->width(),
              .height = node->height(),
              .tint = img->tint(),
              .monochromeTint = img->monochromeTint(),
              .alphaMaskTint = img->alphaMaskTint(),
              .opacity = effectiveOpacity,
              .radius = img->radius(),
              .borderColor = img->borderColor(),
              .borderWidth = img->borderWidth(),
              .fitMode = static_cast<RenderImageFitMode>(img->fitMode()),
              .textureWidth = static_cast<float>(img->textureWidth()),
              .textureHeight = static_cast<float>(img->textureHeight()),
              .transform = imageTransform,
              .scrim = img->scrim(),
              .uvRect = img->uvRect(),
              .premultiplied = img->premultiplied(),
              .cutout = img->cutout(),
          }
      );
    }
    break;
  }
  case NodeType::Glyph: {
    const auto* icon = static_cast<const GlyphNode*>(node);
    if (icon->codepoint() != 0) {
      if (icon->hasShadow()) {
        auto shadowColor = icon->shadowColor();
        shadowColor.a *= effectiveOpacity;
        const Mat3 shadowTransform = worldTransform * Mat3::translation(icon->shadowOffsetX(), icon->shadowOffsetY());
        m_glyphRenderer.drawGlyph(
            renderScale, sw, sh, 0.0F, 0.0F, icon->codepoint(), icon->fontSize(), shadowColor, shadowTransform,
            icon->shadowBlur(), icon->sliding()
        );
      }
      auto color = icon->color();
      color.a *= effectiveOpacity;
      m_glyphRenderer.drawGlyph(
          renderScale, sw, sh, 0.0F, 0.0F, icon->codepoint(), icon->fontSize(), color, worldTransform, 0.0F,
          icon->sliding()
      );
    }
    break;
  }
  case NodeType::Spinner: {
    const auto* spinner = static_cast<const SpinnerNode*>(node);
    auto style = spinner->style();
    style.color.a *= effectiveOpacity;
    m_backend->drawSpinner(sw, sh, node->width(), node->height(), style, worldTransform);
    break;
  }
  case NodeType::CountdownRing: {
    const auto* ring = static_cast<const CountdownRingNode*>(node);
    auto style = ring->style();
    style.color.a *= effectiveOpacity;
    m_backend->drawCountdownRing(sw, sh, node->width(), node->height(), style, worldTransform);
    break;
  }
  case NodeType::Fingerprint: {
    const auto* fingerprint = static_cast<const FingerprintNode*>(node);
    auto style = fingerprint->style();
    style.track.a *= effectiveOpacity;
    style.fill.a *= effectiveOpacity;
    m_backend->drawFingerprint(sw, sh, node->width(), node->height(), style, worldTransform);
    break;
  }
  case NodeType::ScreenCorner: {
    const auto* corner = static_cast<const ScreenCornerNode*>(node);
    auto style = corner->style();
    style.color.a *= effectiveOpacity;
    m_backend->drawScreenCorner(sw, sh, node->width(), node->height(), style, worldTransform);
    break;
  }
  case NodeType::AudioSpectrum: {
    const auto* spectrum = static_cast<const AudioSpectrumNode*>(node);
    auto style = spectrum->style();
    style.color1.a *= effectiveOpacity;
    style.color2.a *= effectiveOpacity;
    const float pixelScaleX = sw > 0.0F ? bw / sw : 1.0F;
    const float pixelScaleY = sh > 0.0F ? bh / sh : 1.0F;
    m_backend->drawAudioSpectrum(
        sw, sh, pixelScaleX, pixelScaleY, node->width(), node->height(), style, spectrum->values(), worldTransform
    );
    break;
  }
  case NodeType::FancyAudioVisualizer: {
    const auto* visualizer = static_cast<const FancyAudioVisualizerNode*>(node);
    if (visualizer->textureId() != 0) {
      auto style = visualizer->style();
      style.primaryColor.a *= effectiveOpacity;
      style.secondaryColor.a *= effectiveOpacity;
      m_backend->drawFancyAudioVisualizer(
          visualizer->textureId(), visualizer->textureWidth(), sw, sh, node->width(), node->height(), style,
          worldTransform
      );
    }
    break;
  }
  case NodeType::Effect: {
    const auto* effect = static_cast<const EffectNode*>(node);
    auto style = effect->style();
    style.bgColor.a *= effectiveOpacity;
    m_backend->drawEffect(sw, sh, node->width(), node->height(), style, worldTransform);
    break;
  }
  case NodeType::Graph: {
    const auto* graph = static_cast<const GraphNode*>(node);
    if (graph->textureId() != 0) {
      auto style = graph->style();
      style.lineColor1.a *= effectiveOpacity;
      style.lineColor2.a *= effectiveOpacity;
      style.lineColor3.a *= effectiveOpacity;
      style.graphFillOpacity *= effectiveOpacity;
      m_backend->drawGraph(
          graph->textureId(), graph->textureWidth(), sw, sh, node->width(), node->height(), style, worldTransform
      );
    }
    break;
  }
  case NodeType::TerminalGrid: {
    const auto* grid = static_cast<const TerminalGridNode*>(node);
    const Mat3 cells = worldTransform * grid->cellTransform();
    const TextureHandle atlas = grid->atlasTexture();
    TerminalGridDraw draw{
        .width = node->width(),
        .height = node->height(),
        .atlas = atlas.id,
        .atlasWidth = atlas.width,
        .atlasHeight = atlas.height,
        .rows = grid->quadRows(),
        .rowHeight = grid->rowHeight(),
        .cursor = grid->cursorQuads(),
        .cursorRow = grid->cursorRow(),
        .surfaceWidth = sw,
        .surfaceHeight = sh,
        .transform = worldTransform,
        .cellTransform = cells,
        .opacity = effectiveOpacity,
        .phases = gridPhases,
    };
    const std::uint32_t bg = grid->background();
    const float bgAlpha = grid->backgroundAlpha();
    draw.background[0] = static_cast<float>((bg >> 16) & 0xFF) / 255.0F * bgAlpha;
    draw.background[1] = static_cast<float>((bg >> 8) & 0xFF) / 255.0F * bgAlpha;
    draw.background[2] = static_cast<float>(bg & 0xFF) / 255.0F * bgAlpha;
    draw.background[3] = bgAlpha;
    if (cells.m[1] == 0.0F && cells.m[3] == 0.0F && cells.m[4] > 0.0F) {
      // The scissor rounds the area out to whole pixels.
      const float pixel = sh / bh;
      draw.areaTop = (area.y0 - pixel - cells.m[7]) / cells.m[4] - 1.0F;
      draw.areaBottom = (area.y1 + pixel - cells.m[7]) / cells.m[4] + 1.0F;
    }
    m_backend->drawTerminalGrid(draw);
    break;
  }
  case NodeType::ShaderScene: {
    const auto* scene = static_cast<const ShaderSceneNode*>(node);
    auto rgb = [](const Color& c) { return std::array<float, 3>{c.r, c.g, c.b}; };
    m_backend->drawShaderScene(ShaderSceneDraw{.source = scene->source(),
                                               .width = node->width(),
                                               .height = node->height(),
                                               .surfaceWidth = sw,
                                               .surfaceHeight = sh,
                                               .scale = renderScale,
                                               .time = scene->time(),
                                               .dark = scene->dark(),
                                               .surface = rgb(scene->surface()),
                                               .text = rgb(scene->text()),
                                               .accent = rgb(scene->accent()),
                                               .signals = scene->signals(),
                                               .secretDim = scene->secretDim(),
                                               .transform = worldTransform,
                                               .opacity = effectiveOpacity});
    break;
  }
  case NodeType::Wallpaper: {
    const auto* wallpaper = static_cast<const WallpaperNode*>(node);
    const bool hasSource1 = wallpaper->sourceKind1() == WallpaperSourceKind::Color || wallpaper->texture1() != 0;
    if (hasSource1) {
      const bool hasSource2 = wallpaper->sourceKind2() == WallpaperSourceKind::Color || wallpaper->texture2() != 0;
      const WallpaperSourceKind sourceKind2 = hasSource2 ? wallpaper->sourceKind2() : wallpaper->sourceKind1();
      const TextureId texture2 = hasSource2 ? wallpaper->texture2() : wallpaper->texture1();
      const Color& sourceColor2 = hasSource2 ? wallpaper->sourceColor2() : wallpaper->sourceColor1();
      const float imageWidth2 = hasSource2 ? wallpaper->imageWidth2() : wallpaper->imageWidth1();
      const float imageHeight2 = hasSource2 ? wallpaper->imageHeight2() : wallpaper->imageHeight1();
      const float progress = hasSource2 ? wallpaper->progress() : 0.0F;
      m_backend->drawWallpaper(
          WallpaperDrawParams{
              .transition = wallpaper->transition(),
              .from =
                  {.kind = wallpaper->sourceKind1(),
                   .texture = wallpaper->texture1(),
                   .color = wallpaper->sourceColor1(),
                   .imageWidth = wallpaper->imageWidth1(),
                   .imageHeight = wallpaper->imageHeight1()},
              .to =
                  {.kind = sourceKind2,
                   .texture = texture2,
                   .color = sourceColor2,
                   .imageWidth = imageWidth2,
                   .imageHeight = imageHeight2},
              .surfaceWidth = sw,
              .surfaceHeight = sh,
              .quadWidth = node->width(),
              .quadHeight = node->height(),
              .progress = progress,
              .fillMode = static_cast<float>(wallpaper->fillMode()),
              .params = wallpaper->transitionParams(),
              .fillColor = wallpaper->fillColor(),
              .transform = worldTransform,
              .span = wallpaper->spanParams(),
          }
      );
    }
    break;
  }
  case NodeType::TextureShader: {
    const auto* shader = static_cast<const TextureShaderNode*>(node);
    if (shader->texture() != 0) {
      m_backend->drawTextureShader(TextureShaderDraw{
          .fragment = shader->fragment(),
          .texture = shader->texture(),
          .uniforms = shader->uniforms(),
          .textures = shader->textures(),
          .surfaceWidth = sw,
          .surfaceHeight = sh,
          .quadWidth = node->width(),
          .quadHeight = node->height(),
          .opacity = effectiveOpacity,
          .transform = worldTransform,
      });
    }
    break;
  }
  case NodeType::Galaxy: {
    const auto* galaxy = static_cast<const GalaxyNode*>(node);
    m_backend->drawGalaxy(GalaxyDraw{
        .key = galaxy->cacheOwner(),
        .points = galaxy->points(),
        .camera = galaxy->camera(),
        .dim = galaxy->dim(),
        .lightSky = galaxy->lightSky(),
        .life = galaxy->life(),
        .scrim = galaxy->scrim(),
        .rings = galaxy->rings(),
        .surfaceWidth = sw,
        .surfaceHeight = sh,
        .quadWidth = node->width(),
        .quadHeight = node->height(),
        .scale = renderScale,
        .opacity = effectiveOpacity,
        .transform = worldTransform,
    });
    break;
  }
  case NodeType::LiveScene: {
    const auto* live = static_cast<const LiveSceneNode*>(node);
    m_backend->drawLiveScene(LiveSceneDraw{
        .scene = live->scene(),
        .seconds = live->seconds(),
        .surfaceWidth = sw,
        .surfaceHeight = sh,
        .scale = renderScale,
        .opacity = effectiveOpacity,
        .transform = worldTransform * live->fit(),
    });
    break;
  }
  case NodeType::LiveArt:
    m_backend->drawLiveArt(LiveArtDraw{
        .art = static_cast<const LiveArtNode*>(node)->art(),
        .width = node->width(),
        .height = node->height(),
        .surfaceWidth = sw,
        .surfaceHeight = sh,
        .scale = renderScale,
        .opacity = effectiveOpacity,
        .transform = worldTransform,
    });
    break;
  case NodeType::RenderProxy:
  case NodeType::Base:
    break;
  }
}

void RenderContext::cleanup() {
  if (m_backend != nullptr) {
    // Need a current context to destroy GL resources, but we may not have a surface.
    m_backend->makeCurrentNoSurface();
  }

  // Text renderers first — they destroy GL textures and need a current context.
  m_textRenderer.cleanup();
  m_glyphRenderer.cleanup();

  if (m_backend != nullptr) {
    m_backend->cleanup();
    m_backend.reset();
  }
  m_glAttach = {};
  m_glState = GlState::None;
}
