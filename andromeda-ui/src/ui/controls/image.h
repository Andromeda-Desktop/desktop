#pragma once

#include "core/signal.h"
#include "render/core/async_texture_cache.h"
#include "render/core/render_styles.h"
#include "render/scene/node.h"
#include "ui/palette.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class ImageNode;
class Renderer;
enum class PixmapFormat;

enum class ImageFit : std::uint8_t {
  Contain,
  Cover,
  Stretch,
};

enum class ImageLoad : std::uint8_t {
  Ready,
  Pending, // the ready callback fires once the decode ends, as Ready or Failed
  Failed,
};

struct ImageRequest {
  int targetSize = 0;
  bool mipmap = false;
  AsyncTextureCache::DecodeOptions decode{};
};

class Image : public Node {
public:
  using AsyncReadyCallback = std::function<void()>;

  Image();
  ~Image() override;

  void setRadius(float radius);
  // Darkens the image's texels with a linear gradient inside the image draw, so a scrimmed image
  // keeps a single antialiased edge instead of needing a rounded rect stacked on top.
  void setScrim(const ImageScrim& scrim);
  void setBorder(const ColorSpec& color, float width);
  void setBorder(const Color& color, float width);
  void setTint(const Color& tint);
  void setAppIconColorization(std::optional<ColorSpec> tint);
  // Alpha-mask recolor for bar widget custom_image (widget Color, not app-icon bake).
  void setForegroundTint(std::optional<ColorSpec> tint);
  void setFit(ImageFit fit);
  // The part of the picture to show: left, top, width and height, each 0 to 1.
  void setUvRect(const std::array<float, 4>& uvRect);
  // Hides what the alpha of `front` covers, which lies over `area` (x, y, width, height) of the scene; an invalid
  // `front` hides nothing. Counts from where the image is now: set again once it has moved.
  void setCutout(TextureId front, const std::array<float, 4>& area);
  // Shows only what the alpha of `front` covers, which lies over the whole image wherever it goes.
  void setShownBy(TextureId front);
  void setPadding(float padding);
  void setAsyncReadyCallback(AsyncReadyCallback callback);

  // The one entry for file images: decodes on the renderer's AsyncTextureCache when it has one, else at once.
  ImageLoad load(Renderer& renderer, const std::string& path, const ImageRequest& request = {});
  [[nodiscard]] ImageLoad loadState() const;
  bool setSourceFile(Renderer& renderer, const std::string& path, int targetSize = 0, bool mipmap = false);
  bool setSourceFile(Renderer& renderer, const std::string& path, int targetSize, bool mipmap, bool centerSquareCrop);
  bool setSourceFileBlurred(
      Renderer& renderer, const std::string& path, int targetSize, int blurRadius, bool mipmap = false
  );
  bool reloadSourceFile(
      Renderer& renderer, const std::string& path, int targetSize = 0, bool mipmap = false,
      bool centerSquareCrop = false
  );
  bool setSourceFileAsync(
      Renderer& renderer, AsyncTextureCache& cache, const std::string& path, int targetSize = 0, bool mipmap = false,
      AsyncTextureCache::DecodeOptions options = {}
  );
  bool setSourceBytes(Renderer& renderer, const std::uint8_t* data, std::size_t size, bool mipmap = false);
  bool setSourceRaw(
      Renderer& renderer, const std::uint8_t* data, std::size_t size, int width, int height, int stride,
      PixmapFormat format, bool mipmap = false
  );

  // Binds a texture that is owned externally (e.g. by a shared thumbnail
  // cache). The Image will NOT unload the texture on clear or destruction.
  void setExternalTexture(Renderer& renderer, TextureHandle handle);

  void clear(Renderer& renderer);

  [[nodiscard]] const std::string& sourcePath() const noexcept { return m_sourcePath; }
  [[nodiscard]] bool hasImage() const noexcept { return m_texture.valid(); }
  // The async decode of the current source failed: the owner shows its fallback.
  [[nodiscard]] bool asyncFailed() const;
  [[nodiscard]] bool hasPendingContent() const override;
  [[nodiscard]] TextureId textureId() const noexcept { return m_texture.id; }
  [[nodiscard]] int sourceWidth() const noexcept { return m_texture.sourceWidth; }
  [[nodiscard]] int sourceHeight() const noexcept { return m_texture.sourceHeight; }
  [[nodiscard]] float aspectRatio() const noexcept {
    return m_texture.width > 0 && m_texture.height > 0
        ? static_cast<float>(m_texture.width) / static_cast<float>(m_texture.height)
        : 1.0F;
  }

  void setSize(float width, float height) override;
  void setFrameSize(float width, float height);

private:
  void doLayout(Renderer& renderer) override;
  void doInvalidateGpuResources(Renderer& renderer) override;
  void doRebindRenderer(Renderer& renderer) override { bindRenderer(renderer); }
  void bindRenderer(Renderer& renderer);
  void applyPalette();
  void onPaletteToneChanged() override { applyPalette(); }
  void updateLayout();
  void clearAsyncSource();
  void storeOwnedRgbaSource(const std::uint8_t* rgba, int width, int height);
  void clearOwnedRgbaSource();
  void subscribeAsyncReady();
  void handleAsyncTextureReady(TextureHandle handle);
  void presentAsyncTexture(TextureHandle handle);
  void storeColorizationSource(const std::uint8_t* rgba, int width, int height);
  void clearColorizationSource();
  void applyAppIconColorizationPrep(std::uint8_t* rgba, int width, int height);
  bool commitColorizedRgba(Renderer& renderer, const std::uint8_t* rgba, int width, int height, bool mipmap);
  void rebakeColorizedTexture();
  void reloadColorizedSource();
  void reloadUncolorizedSource();
  // Images draw on whole buffer pixels. Decodes target the frame's buffer-pixel size, fitted to the source aspect
  // once known, so texels map 1:1; a request well above that is kept as oversampling.
  [[nodiscard]] int textureTargetSize(
      const Renderer& renderer, int requestedTargetSize, const std::string& path, bool centerSquareCrop
  ) const;
  bool setSourceFileImpl(
      Renderer& renderer, const std::string& path, int targetSize, bool mipmap, bool centerSquareCrop, int blurRadius
  );

  ImageNode* m_image = nullptr;
  TextureHandle m_texture{};
  bool m_ownsTexture = false;
  std::string m_sourcePath;
  int m_sourceRequestedTargetSize = 0;
  int m_sourceTargetSize = 0;
  bool m_sourceMipmap = false;
  bool m_sourceCenterSquareCrop = false;
  int m_sourceBlurRadius = 0;
  std::vector<std::uint8_t> m_ownedSourceRgba;
  int m_ownedSourceRgbaWidth = 0;
  int m_ownedSourceRgbaHeight = 0;
  float m_radius = 0.0F;
  float m_padding = 0.0F;
  ImageFit m_fit = ImageFit::Contain;
  ColorSpec m_border = clearColorSpec();
  float m_borderWidth = 0.0F;
  std::optional<ColorSpec> m_appIconColorizeTint;
  std::optional<ColorSpec> m_foregroundTint;
  std::vector<std::uint8_t> m_colorizationSource;
  int m_colorizationSourceWidth = 0;
  int m_colorizationSourceHeight = 0;
  Renderer* m_renderer = nullptr;
  AsyncTextureCache* m_asyncTextureCache = nullptr;
  AsyncTextureCache::ReadySubscription m_asyncReadySub;
  std::string m_asyncSourcePath;
  int m_asyncRequestedTargetSize = 0;
  int m_asyncTargetSize = 0;
  // A cache entry still on screen while a resized or rewritten file decodes; released once the new texture shows.
  struct AsyncRetiring {
    int targetSize = 0;
    AsyncTextureCache::DecodeOptions options;
  };
  std::optional<AsyncRetiring> m_asyncRetiring;
  bool m_asyncMipmap = false;
  AsyncTextureCache::DecodeOptions m_asyncOptions;
  std::uint64_t m_loadStamp = 0; // sourceStamp of the last synchronous load()
  AsyncReadyCallback m_asyncReadyCallback;
  Signal<>::ScopedConnection m_paletteConn;
};
