#include "render/render_target.h"

#include "render/backend/render_backend.h"
#include "render/render_context.h"

#include <cassert>
#include <cmath>
#include <stdexcept>

// ── ScaledRenderer ──────────────────────────────────────────────────────────

ScaledRenderer::ScaledRenderer(RenderContext& context, float fixedScale)
    : m_context(&context), m_fixedScale(fixedScale > 0.0F && std::isfinite(fixedScale) ? fixedScale : 1.0F) {}

float ScaledRenderer::currentScale() const noexcept {
  return m_target != nullptr ? m_target->contentScale() : m_fixedScale;
}

TextMetrics ScaledRenderer::measureText(
    std::string_view text, float fontSize, const TextFont& font, float maxWidth, int maxLines, TextAlign align,
    TextEllipsize ellipsize, bool useMarkup
) {
  assert(m_context != nullptr && "ScaledRenderer measure without a bound RenderContext");
  return m_context->measureTextScaled(
      currentScale(), text, fontSize, font, maxWidth, maxLines, align, ellipsize, useMarkup
  );
}

TextAlphaRaster ScaledRenderer::rasterizeTextAlpha(std::string_view text, float fontSize, const TextFont& font) {
  return m_context != nullptr ? m_context->rasterizeTextAlphaScaled(currentScale(), text, fontSize, font)
                              : TextAlphaRaster{};
}

std::function<TextAlphaRaster()>
ScaledRenderer::deferTextAlpha(std::string_view text, float fontSize, const TextFont& font) {
  if (m_context == nullptr) {
    return {};
  }
  return m_context->deferTextAlphaScaled(currentScale(), text, fontSize, font);
}

void ScaledRenderer::setTextCaching(bool enabled) {
  assert(m_context != nullptr && "ScaledRenderer setTextCaching without a bound RenderContext");
  m_context->setTextCaching(enabled);
}

TextMetrics ScaledRenderer::measureFont(float fontSize, const TextFont& font) {
  assert(m_context != nullptr && "ScaledRenderer measureFont without a bound RenderContext");
  return m_context->measureFontScaled(currentScale(), fontSize, font);
}

TextMetrics ScaledRenderer::measureLine(float fontSize, const TextFont& font) {
  assert(m_context != nullptr && "ScaledRenderer measureLine without a bound RenderContext");
  return m_context->measureFontScaled(currentScale(), fontSize, font, false);
}

void ScaledRenderer::measureTextCursorStops(
    std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets, std::vector<float>& outStops,
    const TextFont& font
) {
  assert(m_context != nullptr && "ScaledRenderer cursor stops without a bound RenderContext");
  m_context->measureTextCursorStopsScaled(currentScale(), text, fontSize, byteOffsets, outStops, font);
}

void ScaledRenderer::measureTextCursorStopsWrapped(
    std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets, float maxWidth,
    std::vector<TextCursorStop>& outStops, const TextFont& font
) {
  assert(m_context != nullptr && "ScaledRenderer wrapped cursor stops without a bound RenderContext");
  m_context->measureTextCursorStopsWrappedScaled(currentScale(), text, fontSize, byteOffsets, maxWidth, outStops, font);
}

void ScaledRenderer::prepareText(std::string_view text, float fontSize, float maxWidth, const TextFont& font) {
  assert(m_context != nullptr && "ScaledRenderer text preparation without a bound RenderContext");
  m_context->prepareTextScaled(currentScale(), text, fontSize, maxWidth, font);
}

void ScaledRenderer::measureTextCharSpans(
    std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets,
    std::vector<TextCharSpan>& outSpans, const TextFont& font
) {
  assert(m_context != nullptr && "ScaledRenderer char spans without a bound RenderContext");
  m_context->measureTextCharSpansScaled(currentScale(), text, fontSize, byteOffsets, outSpans, font);
}

TextMetrics ScaledRenderer::measureGlyph(char32_t codepoint, float fontSize) {
  assert(m_context != nullptr && "ScaledRenderer measureGlyph without a bound RenderContext");
  return m_context->measureGlyphScaled(currentScale(), codepoint, fontSize);
}

AsyncTextureCache* ScaledRenderer::asyncTextures() noexcept {
  return m_context != nullptr ? m_context->asyncTextures() : nullptr;
}

TextureManager& ScaledRenderer::textureManager() {
  assert(m_context != nullptr && "ScaledRenderer textureManager without a bound RenderContext");
  return m_context->textureManager();
}

std::optional<LoadedImageFile> ScaledRenderer::renderToImage(Node& scene, int width, int height) {
  return m_context != nullptr ? m_context->renderToImage(scene, width, height, currentScale()) : std::nullopt;
}

float ScaledRenderer::renderScale() const noexcept { return currentScale(); }

float ScaledRenderer::textScale() const noexcept { return m_context != nullptr ? m_context->textScale() : 1.0F; }

std::uint64_t ScaledRenderer::textMetricsGeneration() const noexcept {
  return m_context != nullptr ? m_context->textMetricsGeneration() : 0;
}

void ScaledRenderer::notifyFontConfigChanged() {
  if (m_context != nullptr) {
    m_context->notifyFontConfigChanged();
  }
}

// ── RenderTarget ────────────────────────────────────────────────────────────

RenderTarget::RenderTarget() { m_renderer.attachTarget(*this); }

RenderTarget::~RenderTarget() { destroy(); }

void RenderTarget::create(std::unique_ptr<NativeEglWindow> window, RenderContext& context) {
  m_renderer.setContext(&context);
  // Without GL the renderer only measures; Surface::ensureRenderTargetReady() creates the GL target.
  if (context.glReady()) {
    create(std::move(window), context.backend());
  }
}

void RenderTarget::create(std::unique_ptr<NativeEglWindow> window, RenderBackend& backend) {
  destroy();
  m_surfaceTarget = backend.createSurfaceTarget(std::move(window));
  if (m_surfaceTarget == nullptr) {
    throw std::runtime_error("render backend failed to create a surface target");
  }
}

void RenderTarget::createOffscreen(RenderContext& context) {
  destroy();
  m_renderer.setContext(&context);
  m_surfaceTarget = context.backend().createOffscreenTarget();
}

void RenderTarget::setContentScale(float scale) noexcept {
  m_contentScale = scale > 0.0F && std::isfinite(scale) ? scale : 1.0F;
}

void RenderTarget::resize(std::uint32_t bufferWidth, std::uint32_t bufferHeight) {
  if (bufferWidth == 0 || bufferHeight == 0) {
    return;
  }

  if (m_bufferWidth != bufferWidth || m_bufferHeight != bufferHeight) {
    m_spare = false; // EGL drops the buffer with the old size
  }
  m_bufferWidth = bufferWidth;
  m_bufferHeight = bufferHeight;

  if (m_surfaceTarget != nullptr) {
    m_surfaceTarget->resize(bufferWidth, bufferHeight);
  }
}

bool RenderTarget::isReady() const noexcept { return m_surfaceTarget != nullptr && m_surfaceTarget->isReady(); }

void RenderTarget::releaseBuffers() {
  if (m_surfaceTarget != nullptr) {
    (void)m_surfaceTarget->releaseBuffers();
  }
  m_spare = false;
  m_newBuffers = 0;
}

void RenderTarget::destroy() {
  releaseBuffers();
  if (m_surfaceTarget != nullptr) {
    m_surfaceTarget->destroy();
    m_surfaceTarget.reset();
  }
  m_bufferWidth = 0;
  m_bufferHeight = 0;
  m_logicalWidth = 0;
  m_logicalHeight = 0;
}
