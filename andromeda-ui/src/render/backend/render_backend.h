#pragma once

#include <array>
#include "render/backend/native_egl_window.h"
#include "render/core/damage_region.h"

#include "render/core/color.h"
#include "render/core/mat3.h"
#include "render/core/picture_compose.h"
#include "render/core/render_styles.h"
#include "render/core/texture_handle.h"
#include "render/core/terminal_grid_draw.h"
#include "render/core/shader_scene_draw.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>

struct GalaxyDraw;
struct LiveArtDraw;
struct LiveSceneDraw;

class GlSharedContext;
class RenderTarget;
class TextureManager;
struct WallpaperDrawParams;
struct WallpaperMaskDrawParams;
struct TextureShaderDraw;

class RenderFramebuffer {
public:
  virtual ~RenderFramebuffer() = default;

  [[nodiscard]] virtual bool valid() const noexcept = 0;
  [[nodiscard]] virtual TextureId colorTexture() const noexcept = 0;
  [[nodiscard]] virtual std::uint32_t width() const noexcept = 0;
  [[nodiscard]] virtual std::uint32_t height() const noexcept = 0;
  virtual void abandon() noexcept = 0;
};

enum class RenderGraphicsResetStatus {
  NoError,
  Guilty,
  Innocent,
  Unknown,
  Purged,
  Other,
};

enum class RenderBlendMode {
  Disabled,
  StraightAlpha,
  PremultipliedAlpha,
  DestinationOut,
};

enum class RenderImageFitMode : std::uint8_t {
  Stretch,
  Cover,
  Contain,
};

struct RenderImageDraw {
  TextureId texture;
  float surfaceWidth = 0.0F;
  float surfaceHeight = 0.0F;
  float width = 0.0F;
  float height = 0.0F;
  Color tint = rgba(1.0F, 1.0F, 1.0F, 1.0F);
  bool monochromeTint = false;
  bool alphaMaskTint = false;
  float opacity = 1.0F;
  float radius = 0.0F;
  Color borderColor = rgba(0.0F, 0.0F, 0.0F, 0.0F);
  float borderWidth = 0.0F;
  RenderImageFitMode fitMode = RenderImageFitMode::Stretch;
  float textureWidth = 0.0F;
  float textureHeight = 0.0F;
  Mat3 transform = Mat3::identity();
  ImageScrim scrim{};
  // Texture sub-rect (u, v, width, height) the image samples, after the fit mode.
  std::array<float, 4> uvRect{0.0F, 0.0F, 1.0F, 1.0F};
  // The texture holds premultiplied alpha (a layer), drawn as it is: no tint, scrim or border.
  bool premultiplied = false;
  ImageFade fade{};
  ImageCutout cutout{};
};

// An offscreen layer begun by RenderBackend::beginLayer: draws land in its bottom-left width x height pixels.
struct RenderLayer {
  TextureId texture;
  std::uint32_t textureWidth = 0;
  std::uint32_t textureHeight = 0;
};

struct RenderGlyphDraw {
  TextureId texture;
  float surfaceWidth = 0.0F;
  float surfaceHeight = 0.0F;
  float width = 0.0F;
  float height = 0.0F;
  float u0 = 0.0F;
  float v0 = 0.0F;
  float u1 = 1.0F;
  float v1 = 1.0F;
  float opacity = 1.0F;
  Color tint = rgba(1.0F, 1.0F, 1.0F, 1.0F);
  bool tinted = false;
  Mat3 transform = Mat3::identity();
};

// Alpha-coverage quads from one texture, tinted alike: 6 vertices per quad, positions in surface pixels.
struct RenderGlyphRun {
  TextureId texture;
  float surfaceWidth = 0.0F;
  float surfaceHeight = 0.0F;
  std::span<const float> positions; // x, y per vertex
  std::span<const float> texcoords; // u, v per vertex
  float opacity = 1.0F;
  Color tint = rgba(1.0F, 1.0F, 1.0F, 1.0F);
  bool color = false; // texture holds premultiplied RGBA glyphs, drawn at opacity; else alpha coverage times tint
};

struct RenderScissor {
  std::int32_t x = 0;
  std::int32_t y = 0;
  std::int32_t width = 0;
  std::int32_t height = 0;
  bool operator==(const RenderScissor&) const = default;
};

// A rounded rectangle that cuts draws: `transform` places it on the surface.
struct RenderRoundedClip {
  float width = 0.0F;
  float height = 0.0F;
  Radii radii;
  Mat3 transform = Mat3::identity();
};

class RenderSurfaceTarget {
public:
  virtual ~RenderSurfaceTarget() = default;

  virtual void resize(std::uint32_t bufferWidth, std::uint32_t bufferHeight) = 0;
  virtual void destroy() = 0;
  // Frees a window's buffers and keeps the window: isReady() is false until the next resize(). False: nothing to free.
  virtual bool releaseBuffers() { return false; }

  [[nodiscard]] virtual bool isReady() const noexcept = 0;
};

// A picture on its way back from the GPU. Destroy it on the render thread, before the backend.
class RenderPictureRead {
public:
  virtual ~RenderPictureRead() = default;

  // A sync_file fd that signals once map() does not block, -1 when it does not now. The caller owns it.
  [[nodiscard]] virtual int takeFence() = 0;
  // The pixels as picture::composeCpu() writes them; empty when they cannot be mapped. Any thread may read them while
  // this object lives.
  [[nodiscard]] virtual std::span<const std::uint8_t> map() = 0;
};

class RenderBackend {
public:
  virtual ~RenderBackend() = default;

  // Draws `layout` from `textures`, which go with `sources` by index, and reads it back without blocking. Null when the
  // driver cannot: before GLES 3, a picture over the texture size limit, or no memory.
  [[nodiscard]] virtual std::unique_ptr<RenderPictureRead> readPicture(
      const picture::Layout& layout, std::span<const picture::Source> sources, std::span<const TextureId> textures
  ) = 0;
  // Whether readPicture() can work at all.
  [[nodiscard]] virtual bool canReadPictures() = 0;
  // Builds what the first readPicture() would otherwise build, for the wait before the picture is there.
  virtual void preparePictureRead() = 0;

  virtual void initialize(GlSharedContext& shared) = 0;
  virtual void cleanup() = 0;

  // Returns false if the surface could not be made current (e.g. invalidated
  // during compositor teardown); callers must skip the frame, not treat it as fatal.
  virtual bool makeCurrent(RenderTarget& target) = 0;
  // Returns false if the surfaceless context could not be made current (e.g. lost on resume);
  // best-effort callers may ignore it, GPU paths must skip the work, not treat it as fatal.
  virtual bool makeCurrentNoSurface() = 0;
  // Returns false if the frame could not begin; callers must skip drawing and endFrame.
  // Makes the target current and sets viewport and blending; does not clear (the caller clears what it repaints).
  virtual bool beginFrame(RenderTarget& target) = 0;
  // Frames since the current back buffer was last presented; 0 when unknown (repaint everything).
  [[nodiscard]] virtual int bufferAge(RenderTarget& target) = 0;
  // `damage`: changed rects in buffer pixels, top-left origin; empty presents the whole buffer.
  // Returns false if the frame was not presented; the surface keeps the one before.
  [[nodiscard]] virtual bool endFrame(RenderTarget& target, std::span<const DamageRect> damage = {}) = 0;
  // Ends a frame that is not shown: its draws start now, and the next beginFrame() goes on with the same buffer.
  virtual void submitDraws() = 0;
  [[nodiscard]] virtual RenderGraphicsResetStatus graphicsResetStatus() = 0;
  // ANDROMEDA_PROFILE: rects, glyph runs and images drawn through merged draws, and those draw calls, since the last
  // call.
  struct BatchStats {
    std::uint32_t items = 0;
    std::uint32_t draws = 0;
    float painted = 0.0F; // surface pixels, each as often as a queued draw covered it
  };
  [[nodiscard]] virtual BatchStats takeBatchStats() { return {}; }
  virtual void invalidateGpuResources() = 0;
  // Tear down a lost context without attempting to preserve its invalid GL objects.
  virtual void abandonAfterGraphicsReset() noexcept = 0;

  [[nodiscard]] virtual std::unique_ptr<RenderSurfaceTarget>
  createSurfaceTarget(std::unique_ptr<NativeEglWindow> window) = 0;
  // Renders into GPU memory instead of a window, for processes without a compositor connection.
  [[nodiscard]] virtual std::unique_ptr<RenderSurfaceTarget> createOffscreenTarget() = 0;
  // Copies an offscreen target's last frame as top-down RGBA8 rows, premultiplied alpha;
  // `rgba` holds bufferWidth * bufferHeight * 4 bytes. False when the target has no frame.
  virtual bool readPixels(RenderTarget& target, std::span<std::uint8_t> rgba) = 0;
  // The colour texture of an offscreen target's last frame (bottom row first, premultiplied alpha) once the GPU has
  // drawn it, so another context of the share group may sample it. Empty when the target has no frame.
  [[nodiscard]] virtual TextureId finishedOffscreenTexture(RenderTarget& target) = 0;
  [[nodiscard]] virtual std::unique_ptr<RenderFramebuffer>
  createFramebuffer(std::uint32_t width, std::uint32_t height) = 0;
  virtual void bindFramebuffer(const RenderFramebuffer& framebuffer) = 0;
  virtual void bindDefaultFramebuffer() = 0;
  // Redirects draws to a cleared, transparent layer of at least width x height pixels, with no scissor and no rounded
  // clip, until endLayer() restores the framebuffer, viewport and scissor of the frame, again with no rounded clip.
  // Layers do not nest. Empty when the layer cannot be made; then nothing changes.
  [[nodiscard]] virtual std::optional<RenderLayer> beginLayer(std::uint32_t width, std::uint32_t height) = 0;
  virtual void endLayer() = 0;
  // Frees the layer's memory; the next beginLayer() makes it again.
  virtual void releaseLayer() = 0;
  // Drops live-art resources whose owners are gone; the context must be current.
  virtual void releaseUnusedLiveArt() {}
  // Frees what only a running wallpaper transition draws with. The context must be current.
  virtual void releaseWallpaperEffects() = 0;
  // Until something draws elsewhere, the driver keeps the buffers of the last target.
  virtual void forgetLastTarget() = 0;
  // Mesa's software driver keeps the textures and buffers of finished draws until their scene is used again, some for
  // good. New contexts in the same share group let go of them; other drivers keep theirs. Does nothing while a
  // framebuffer lives: it belongs to its context.
  virtual void renewContext(GlSharedContext& shared) = 0;
  virtual void setViewport(std::uint32_t width, std::uint32_t height) = 0;
  virtual void clear(Color color) = 0;
  // Makes the scissored part of the target transparent.
  virtual void erase(float surfaceWidth, float surfaceHeight) = 0;
  virtual void setBlendMode(RenderBlendMode mode) = 0;
  [[nodiscard]] virtual int maxTextureSize() = 0;
  virtual void setScissor(RenderScissor scissor) = 0;
  virtual void disableScissor() = 0;
  // From now on draws land only inside every one of `clips` (outermost first), until the next call, layer or frame.
  virtual void setRoundedClips(float surfaceWidth, float surfaceHeight, std::span<const RenderRoundedClip> clips) = 0;
  virtual void drawRect(
      float surfaceWidth, float surfaceHeight, float width, float height, const RoundedRectStyle& style,
      const Mat3& transform
  ) = 0;
  virtual void drawImage(const RenderImageDraw& draw) = 0;
  virtual void drawGlyph(const RenderGlyphDraw& draw) = 0;
  virtual void drawGlyphRun(const RenderGlyphRun& run) = 0;
  // Draws queued batches now: before a texture they read changes outside a draw call.
  virtual void flushBatches() = 0;
  virtual void drawSpinner(
      float surfaceWidth, float surfaceHeight, float width, float height, const SpinnerStyle& style,
      const Mat3& transform
  ) = 0;
  virtual void drawCountdownRing(
      float surfaceWidth, float surfaceHeight, float width, float height, const CountdownRingStyle& style,
      const Mat3& transform
  ) = 0;
  virtual void drawFingerprint(
      float surfaceWidth, float surfaceHeight, float width, float height, const FingerprintStyle& style,
      const Mat3& transform
  ) = 0;
  virtual void drawScreenCorner(
      float surfaceWidth, float surfaceHeight, float width, float height, const ScreenCornerStyle& style,
      const Mat3& transform
  ) = 0;
  virtual void drawAudioSpectrum(
      float surfaceWidth, float surfaceHeight, float pixelScaleX, float pixelScaleY, float width, float height,
      const AudioSpectrumStyle& style, std::span<const float> values, const Mat3& transform
  ) = 0;
  virtual void drawFancyAudioVisualizer(
      TextureId audioTexture, int textureWidth, float surfaceWidth, float surfaceHeight, float width, float height,
      const FancyAudioVisualizerStyle& style, const Mat3& transform
  ) = 0;
  virtual void drawEffect(
      float surfaceWidth, float surfaceHeight, float width, float height, const EffectStyle& style,
      const Mat3& transform
  ) = 0;
  virtual void drawGraph(
      TextureId dataTexture, int textureWidth, float surfaceWidth, float surfaceHeight, float width, float height,
      const GraphStyle& style, const Mat3& transform
  ) = 0;
  virtual void drawTerminalGrid(const TerminalGridDraw& grid) = 0;
  virtual void drawShaderScene(const ShaderSceneDraw& scene) = 0;
  virtual void drawWallpaper(const WallpaperDrawParams& params) = 0;
  virtual void drawWallpaperMask(const WallpaperMaskDrawParams& params) = 0;
  virtual void drawTextureShader(const TextureShaderDraw& draw) = 0;
  virtual void drawGalaxy(const GalaxyDraw& draw) = 0;
  virtual void drawLiveScene(const LiveSceneDraw& draw) = 0;
  virtual void drawLiveArt(const LiveArtDraw& draw) = 0;
  virtual void drawFullscreenTexture(TextureId texture, bool flipY) = 0;
  virtual void drawFullscreenTint(Color color) = 0;
  virtual void drawFramebufferBlur(
      TextureId sourceTexture, std::uint32_t width, std::uint32_t height, float directionX, float directionY,
      float radius
  ) = 0;

  [[nodiscard]] virtual TextureManager& textureManager() = 0;

  // Retrying an approximation invalidates old target pixels once, without discarding their GPU resources.
  [[nodiscard]] std::uint64_t contentRecoveryVersion() const noexcept { return m_contentRecoveryVersion; }

protected:
  void invalidateApproximatePixels() noexcept { ++m_contentRecoveryVersion; }

private:
  std::uint64_t m_contentRecoveryVersion = 0;
};

[[nodiscard]] std::unique_ptr<RenderBackend> createDefaultRenderBackend();
[[nodiscard]] std::unique_ptr<TextureManager> createDefaultTextureManager();
