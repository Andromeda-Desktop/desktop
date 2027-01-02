#pragma once

#include <utility>

#include "render/core/damage_region.h"

#include "render/core/renderer.h"
#include "render/core/wallpaper_types.h"

#include <cstdint>
#include <memory>
#include <optional>

class NativeEglWindow;

class RenderBackend;
class RenderContext;
class RenderSurfaceTarget;
class RenderTarget;

// A Renderer view whose scale is not ambient process-wide state.
//
// Two modes share one forwarding implementation:
//  - Target-bound: embedded by value in a RenderTarget; renderScale() reads the
//    owning target's contentScale() on every call.
//  - Fixed-scale: a stack/local object carrying an explicit scale for
//    measurement that must happen before a surface target exists.
//
// All Renderer methods forward to the shared RenderContext with an explicit
// scale, so measuring/drawing through one view never mutates another view's
// scale. The view holds no cache/backend of its own.
class ScaledRenderer final : public Renderer {
public:
  ScaledRenderer() = default;
  // Fixed-scale mode: measurement before any surface target exists.
  ScaledRenderer(RenderContext& context, float fixedScale);

  ScaledRenderer(const ScaledRenderer&) = delete;
  ScaledRenderer& operator=(const ScaledRenderer&) = delete;

  // Target-bound wiring, driven by the owning RenderTarget.
  void attachTarget(const RenderTarget& target) noexcept { m_target = &target; }
  void setContext(RenderContext* context) noexcept { m_context = context; }

  [[nodiscard]] TextMetrics measureText(
      std::string_view text, float fontSize, const TextFont& font = {}, float maxWidth = 0.0F, int maxLines = 0,
      TextAlign align = TextAlign::Start, TextEllipsize ellipsize = TextEllipsize::End, bool useMarkup = false
  ) override;
  [[nodiscard]] TextMetrics measureFont(float fontSize, const TextFont& font = {}) override;
  [[nodiscard]] TextMetrics measureLine(float fontSize, const TextFont& font) override;
  [[nodiscard]] TextAlphaRaster rasterizeTextAlpha(std::string_view text, float fontSize, const TextFont& font) override;
  [[nodiscard]] std::function<TextAlphaRaster()>
  deferTextAlpha(std::string_view text, float fontSize, const TextFont& font) override;
  void setTextCaching(bool enabled) override;
  void measureTextCursorStops(
      std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets, std::vector<float>& outStops,
      const TextFont& font = {}
  ) override;
  void measureTextCursorStopsWrapped(
      std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets, float maxWidth,
      std::vector<TextCursorStop>& outStops, const TextFont& font = {}
  ) override;
  void prepareText(std::string_view text, float fontSize, float maxWidth, const TextFont& font) override;
  void measureTextCharSpans(
      std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets,
      std::vector<TextCharSpan>& outSpans, const TextFont& font = {}
  ) override;
  [[nodiscard]] TextMetrics measureGlyph(char32_t codepoint, float fontSize) override;
  [[nodiscard]] TextureManager& textureManager() override;
  [[nodiscard]] std::optional<LoadedImageFile> renderToImage(Node& scene, int width, int height) override;
  [[nodiscard]] AsyncTextureCache* asyncTextures() noexcept override;
  [[nodiscard]] float renderScale() const noexcept override;
  [[nodiscard]] std::uint64_t textMetricsGeneration() const noexcept override;
  [[nodiscard]] float textScale() const noexcept override;
  void notifyFontConfigChanged() override;

private:
  [[nodiscard]] float currentScale() const noexcept;

  RenderContext* m_context = nullptr;
  const RenderTarget* m_target = nullptr;
  float m_fixedScale = 1.0F;
};

class RenderTarget {
public:
  RenderTarget();
  ~RenderTarget();

  RenderTarget(const RenderTarget&) = delete;
  RenderTarget& operator=(const RenderTarget&) = delete;

  void create(std::unique_ptr<NativeEglWindow> window, RenderContext& context);
  void create(std::unique_ptr<NativeEglWindow> window, RenderBackend& backend);
  // A target without a window; read frames with RenderContext::readPixels.
  void createOffscreen(RenderContext& context);
  void resize(std::uint32_t bufferWidth, std::uint32_t bufferHeight);
  // Frees a window's buffers and keeps the window and the size; the next resize() makes new ones.
  void releaseBuffers();
  void destroy();

  [[nodiscard]] std::uint32_t bufferWidth() const noexcept { return m_bufferWidth; }
  [[nodiscard]] std::uint32_t bufferHeight() const noexcept { return m_bufferHeight; }
  [[nodiscard]] std::uint32_t logicalWidth() const noexcept { return m_logicalWidth; }
  [[nodiscard]] std::uint32_t logicalHeight() const noexcept { return m_logicalHeight; }
  [[nodiscard]] bool isReady() const noexcept;
  [[nodiscard]] RenderSurfaceTarget* surfaceTarget() noexcept { return m_surfaceTarget.get(); }
  [[nodiscard]] const RenderSurfaceTarget* surfaceTarget() const noexcept { return m_surfaceTarget.get(); }

  // This target's stable Renderer view. Retained callbacks and components keep
  // this reference for the target's lifetime; destroying the GPU surface target
  // does not replace the view object.
  [[nodiscard]] Renderer& renderer() noexcept { return m_renderer; }
  [[nodiscard]] const Renderer& renderer() const noexcept { return m_renderer; }

  // Physical render scale = buffer-to-logical ratio. Set by the owning surface
  // from its resolved scale; the renderer view reads it on every call.
  void setContentScale(float scale) noexcept;
  [[nodiscard]] float contentScale() const noexcept { return m_contentScale; }

  // Damage of recent frames for buffer-age repaint, and the buffer size it belongs to.
  [[nodiscard]] DamageHistory& damageHistory() noexcept { return m_damageHistory; }
  [[nodiscard]] std::uint64_t contentRecoveryVersion() const noexcept { return m_contentRecoveryVersion; }
  void syncContentRecoveryVersion(std::uint64_t version) noexcept {
    if (std::exchange(m_contentRecoveryVersion, version) != version) {
      forgetPixels();
    }
  }
  // True when the buffer size changed or the pixels were forgotten since the last call: the old pixels are not tracked.
  [[nodiscard]] bool takeDamageReset() noexcept {
    const bool changed = pixelsForgotten();
    m_damageWidth = m_bufferWidth;
    m_damageHeight = m_bufferHeight;
    return changed;
  }
  // The next frame repaints everything. Whoever replaces the scene root calls it: the old tree's pixels have no nodes
  // left to damage them, and a new root can sit at the freed one's address.
  void forgetPixels() noexcept { m_damageWidth = 0; }
  [[nodiscard]] bool pixelsForgotten() const noexcept {
    return m_damageWidth != m_bufferWidth || m_damageHeight != m_bufferHeight;
  }

  // The next buffer holds the last frame although no frame was shown from it (RenderContext::drawSpare).
  void keepSpare() noexcept {
    m_spare = true;
    ++m_newBuffers;
  }
  [[nodiscard]] bool hasSpare() const noexcept { return m_spare; }
  [[nodiscard]] bool takeSpare() noexcept { return std::exchange(m_spare, false); }
  void countNewBuffer() noexcept { ++m_newBuffers; }
  // Buffers that frames and spares were first drawn to since create(); the driver may have freed some of them.
  [[nodiscard]] std::uint32_t newBuffers() const noexcept { return m_newBuffers; }
  // True when the wallpaper mask (set, cleared, moved or a new image: WallpaperMaskDrawParams::revision) differs from
  // the last frame's.
  [[nodiscard]] bool takeWallpaperMaskChange(const WallpaperMaskDrawParams* mask) {
    std::optional<WallpaperMaskDrawParams> now;
    if (mask != nullptr) {
      now = *mask;
    }
    const bool changed = now != m_wallpaperMask;
    m_wallpaperMask = now;
    return changed;
  }

  // EGL may present a back buffer fetched before a resize at its old size; the next frame must repaint fully.
  void markStaleSizeSwap() noexcept {
    m_staleSizeSwap = true;
    forgetPixels();
  }
  [[nodiscard]] bool takeStaleSizeSwap() noexcept { return std::exchange(m_staleSizeSwap, false); }

  void setLogicalSize(std::uint32_t w, std::uint32_t h) noexcept {
    m_logicalWidth = w;
    m_logicalHeight = h;
  }

private:
  std::unique_ptr<RenderSurfaceTarget> m_surfaceTarget;
  ScaledRenderer m_renderer;
  float m_contentScale = 1.0F;
  DamageHistory m_damageHistory;
  std::uint64_t m_contentRecoveryVersion = 0;
  std::uint32_t m_damageWidth = 0;
  std::uint32_t m_damageHeight = 0;
  bool m_staleSizeSwap = false;
  bool m_spare = false;
  std::uint32_t m_newBuffers = 0;
  std::optional<WallpaperMaskDrawParams> m_wallpaperMask;
  std::uint32_t m_bufferWidth = 0;
  std::uint32_t m_bufferHeight = 0;
  std::uint32_t m_logicalWidth = 0;
  std::uint32_t m_logicalHeight = 0;
};
