#pragma once

#include "render/backend/draw_batches.h"
#include "render/backend/gles_framebuffer.h"
#include "render/backend/gles_picture_reader.h"
#include "render/backend/gles_texture_manager.h"
#include "render/backend/render_backend.h"
#include "render/core/shader_program.h"
#include "render/programs/audio_spectrum_program.h"
#include "render/programs/blur_program.h"
#include "render/programs/countdown_ring_program.h"
#include "render/programs/effect_program.h"
#include "render/programs/fancy_audio_visualizer_program.h"
#include "render/programs/fingerprint_program.h"
#include "render/programs/galaxy_program.h"
#include "render/programs/live_scene_program.h"
#include "render/programs/graph_program.h"
#include "render/programs/image_program.h"
#include "render/programs/quad_program.h"
#include "render/programs/rect_program.h"
#include "render/programs/sakura_program.h"
#include "render/programs/screen_corner_program.h"
#include "render/programs/shader_scene_program.h"
#include "render/programs/spinner_program.h"
#include "render/programs/terminal_grid_program.h"
#include "render/programs/texture_shader_program.h"
#include "render/programs/turning_galaxy_program.h"
#include "render/programs/wallpaper_mask_program.h"
#include "render/programs/wallpaper_program.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

struct GpuSplitTimer;

class GlesRenderBackend final : public RenderBackend {
public:
  GlesRenderBackend();
  ~GlesRenderBackend() override;

  GlesRenderBackend(const GlesRenderBackend&) = delete;
  GlesRenderBackend& operator=(const GlesRenderBackend&) = delete;

  void initialize(GlSharedContext& shared) override;
  void cleanup() override;

  bool makeCurrent(RenderTarget& target) override;
  bool makeCurrentNoSurface() override;
  bool beginFrame(RenderTarget& target) override;
  [[nodiscard]] int bufferAge(RenderTarget& target) override;
  [[nodiscard]] bool endFrame(RenderTarget& target, std::span<const DamageRect> damage = {}) override;
  void submitDraws() override;
  [[nodiscard]] RenderGraphicsResetStatus graphicsResetStatus() override;
  void invalidateGpuResources() override;
  void abandonAfterGraphicsReset() noexcept override;

  [[nodiscard]] std::unique_ptr<RenderSurfaceTarget>
  createSurfaceTarget(std::unique_ptr<NativeEglWindow> window) override;
  [[nodiscard]] std::unique_ptr<RenderSurfaceTarget> createOffscreenTarget() override;
  bool readPixels(RenderTarget& target, std::span<std::uint8_t> rgba) override;
  [[nodiscard]] TextureId finishedOffscreenTexture(RenderTarget& target) override;
  [[nodiscard]] std::unique_ptr<RenderFramebuffer>
  createFramebuffer(std::uint32_t width, std::uint32_t height) override;
  void bindFramebuffer(const RenderFramebuffer& framebuffer) override;
  void bindDefaultFramebuffer() override;
  [[nodiscard]] std::optional<RenderLayer> beginLayer(std::uint32_t width, std::uint32_t height) override;
  void endLayer() override;
  void releaseLayer() override;
  void releaseUnusedLiveArt() override;
  void releaseWallpaperEffects() override { m_wallpaperProgram.releaseEffects(); }
  void forgetLastTarget() override;
  void renewContext(GlSharedContext& shared) override;
  void setViewport(std::uint32_t width, std::uint32_t height) override;
  void clear(Color color) override;
  void erase(float surfaceWidth, float surfaceHeight) override;
  void setBlendMode(RenderBlendMode mode) override;
  [[nodiscard]] int maxTextureSize() override;
  void setScissor(RenderScissor scissor) override;
  void disableScissor() override;
  void setRoundedClips(float surfaceWidth, float surfaceHeight, std::span<const RenderRoundedClip> clips) override;
  void drawRect(
      float surfaceWidth, float surfaceHeight, float width, float height, const RoundedRectStyle& style,
      const Mat3& transform
  ) override;
  void drawImage(const RenderImageDraw& draw) override;
  void drawGlyph(const RenderGlyphDraw& draw) override;
  void drawGlyphRun(const RenderGlyphRun& run) override;
  void flushBatches() override;
  [[nodiscard]] std::unique_ptr<RenderPictureRead> readPicture(
      const picture::Layout& layout, std::span<const picture::Source> sources, std::span<const TextureId> textures
  ) override;
  [[nodiscard]] bool canReadPictures() override;
  void preparePictureRead() override;
  void drawSpinner(
      float surfaceWidth, float surfaceHeight, float width, float height, const SpinnerStyle& style,
      const Mat3& transform
  ) override;
  void drawCountdownRing(
      float surfaceWidth, float surfaceHeight, float width, float height, const CountdownRingStyle& style,
      const Mat3& transform
  ) override;
  void drawFingerprint(
      float surfaceWidth, float surfaceHeight, float width, float height, const FingerprintStyle& style,
      const Mat3& transform
  ) override;
  void drawScreenCorner(
      float surfaceWidth, float surfaceHeight, float width, float height, const ScreenCornerStyle& style,
      const Mat3& transform
  ) override;
  void drawAudioSpectrum(
      float surfaceWidth, float surfaceHeight, float pixelScaleX, float pixelScaleY, float width, float height,
      const AudioSpectrumStyle& style, std::span<const float> values, const Mat3& transform
  ) override;
  void drawFancyAudioVisualizer(
      TextureId audioTexture, int textureWidth, float surfaceWidth, float surfaceHeight, float width, float height,
      const FancyAudioVisualizerStyle& style, const Mat3& transform
  ) override;
  void drawEffect(
      float surfaceWidth, float surfaceHeight, float width, float height, const EffectStyle& style,
      const Mat3& transform
  ) override;
  void drawGraph(
      TextureId dataTexture, int textureWidth, float surfaceWidth, float surfaceHeight, float width, float height,
      const GraphStyle& style, const Mat3& transform
  ) override;
  void drawTerminalGrid(const TerminalGridDraw& grid) override;
  void drawShaderScene(const ShaderSceneDraw& scene) override;
  void drawWallpaper(const WallpaperDrawParams& params) override;
  void drawWallpaperMask(const WallpaperMaskDrawParams& params) override;
  void drawTextureShader(const TextureShaderDraw& draw) override;
  void drawGalaxy(const GalaxyDraw& draw) override;
  void drawLiveScene(const LiveSceneDraw& draw) override;
  void drawLiveArt(const LiveArtDraw& draw) override;
  void drawFullscreenTexture(TextureId texture, bool flipY) override;
  void drawFullscreenTint(Color color) override;
  void drawFramebufferBlur(
      TextureId sourceTexture, std::uint32_t width, std::uint32_t height, float directionX, float directionY,
      float radius
  ) override;

  [[nodiscard]] TextureManager& textureManager() override { return m_textureManager; }

private:
  // Draws the first `count` queued batches.
  void flushFirst(std::size_t count, const std::optional<RenderScissor>& scissor = std::nullopt);
  // Before a draw that is not queued.
  void startDirectDraw();
  void applyScissor(const std::optional<RenderScissor>& scissor);
  [[nodiscard]] ClipSpace clipSpace(float surfaceWidth, float surfaceHeight) const;
  // m_scissor in surface pixels.
  [[nodiscard]] std::optional<DamageRect> cut(float surfaceWidth, float surfaceHeight) const;
  // Quads of 6 vertices (surface pixels, texture coordinates) from one texture.
  void queueQuads(
      DrawBatches::Kind kind, TextureId texture, float surfaceWidth, float surfaceHeight,
      std::span<const float> positions, std::span<const float> texcoords, float opacity, const Color& tint
  );
  void queueQuad(
      DrawBatches::Kind kind, TextureId texture, float surfaceWidth, float surfaceHeight, float width, float height,
      const std::array<float, 4>& uvRect, float opacity, const Color& tint, const Mat3& transform
  );
  void queueRect(
      float surfaceWidth, float surfaceHeight, float width, float height, const RoundedRectStyle& style,
      const Mat3& transform
  );
  [[nodiscard]] std::vector<float>& queue(DrawBatches::Kind kind, TextureId texture, const DrawBatches::Area& area);
  // Whether the image shader would only copy texels here: whole pixels, no corner, border, scrim or fade.
  [[nodiscard]] bool isPlainCopy(const RenderImageDraw& draw, const DamageRect& area) const;
  [[nodiscard]] BatchStats takeBatchStats() override { return std::exchange(m_batchStats, {}); }
  void drawFullscreenQuad(const ShaderProgram& program);
  // The state kept here is not the one of a new context.
  void forgetContextState();
  void ensureFullscreenTextureProgram();
  void ensureFullscreenTintProgram();
  void destroyGpuObjects();
  void abandonGpuObjects() noexcept;

  GlSharedContext* m_shared = nullptr;
  EGLDisplay m_display = EGL_NO_DISPLAY;
  bool m_bufferAge = false;
  PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC m_swapWithDamage = nullptr;
  EGLConfig m_config = nullptr;
  EGLContext m_context = EGL_NO_CONTEXT;
  bool m_ownsContext = false;
  int m_maxTextureSize = 0;
  bool m_viewportValid = false;
  std::uint32_t m_viewportWidth = 0;
  std::uint32_t m_viewportHeight = 0;
  std::optional<RenderBlendMode> m_blendMode;
  // The scissor of the next draws. Queued draws are cut to it when they are queued, so a change ends no batch.
  std::optional<RenderScissor> m_scissor;
  std::optional<RenderScissor> m_glScissor; // the one GL has; none: the test is off
  std::vector<ShaderClip> m_roundedClips;   // of the last setRoundedClips()
  ShaderClipMask m_clipMask;
  std::vector<ShaderClip> m_clipScratch; // overflow only; the common path keeps its stack array
  bool m_clipMaskUsed = false;
  bool m_clipMaskFailed = false; // until a release that allows a retry: the innermost clips stand in for the mask
  bool m_deepClipsLogged = false;
  GlesTextureManager m_textureManager;
  GlesPictureReader m_pictureReader{*this};
  RectProgram m_rectProgram;
  // Vertices of RectProgram::appendBatched and QuadProgram::append.
  DrawBatches m_batches;
  std::vector<float> m_cutPositions; // scratch of queueQuads()
  std::vector<float> m_cutTexcoords;
  BatchStats m_batchStats;
  // ANDROMEDA_PROFILE only: GPU time per frame split into terminal grid phases and the rest.
  std::unique_ptr<GpuSplitTimer> m_gpuTimer;
  void gpuMark(std::uint8_t kind);
  ImageProgram m_imageProgram;
  QuadProgram m_quadProgram;
  SpinnerProgram m_spinnerProgram;
  CountdownRingProgram m_countdownRingProgram;
  FingerprintProgram m_fingerprintProgram;
  ScreenCornerProgram m_screenCornerProgram;
  AudioSpectrumProgram m_audioSpectrumProgram;
  FancyAudioVisualizerProgram m_fancyAudioVisualizerProgram;
  EffectProgram m_effectProgram;
  GraphProgram m_graphProgram;
  TerminalGridProgram m_terminalGridProgram;
  ShaderSceneProgram m_shaderSceneProgram;
  WallpaperProgram m_wallpaperProgram;
  WallpaperMaskProgram m_wallpaperMaskProgram;
  TextureShaderProgram m_textureShaderProgram;
  GalaxyProgram m_galaxyProgram;
  LiveSceneProgram m_liveSceneProgram;
  SakuraProgram m_sakuraProgram;
  TurningGalaxyProgram m_turningGalaxyProgram;
  BlurProgram m_blurProgram;
  ShaderProgram m_fullscreenTextureProgram;
  ShaderProgram m_fullscreenTintProgram;
  // beginLayer's framebuffer, grown on demand, and the frame state endLayer() puts back.
  std::unique_ptr<GlesFramebuffer> m_layer;
  struct LayerReturn {
    GLint framebuffer = 0;
    std::uint32_t viewportWidth = 0;
    std::uint32_t viewportHeight = 0;
    std::optional<RenderScissor> scissor;
  };
  std::optional<LayerReturn> m_layerReturn;
};
