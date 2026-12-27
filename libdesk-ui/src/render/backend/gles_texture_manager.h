#pragma once

#include "render/core/texture_manager.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

class GlesTextureManager final : public TextureManager {
public:
  GlesTextureManager();
  [[nodiscard]] std::uint64_t generation() const noexcept override { return m_generation; }
  ~GlesTextureManager() override;

  GlesTextureManager(const GlesTextureManager&) = delete;
  GlesTextureManager& operator=(const GlesTextureManager&) = delete;

  [[nodiscard]] TextureHandle
  loadFromRgba(const std::uint8_t* data, int width, int height, bool mipmap = false) override;
  [[nodiscard]] TextureHandle loadFromRaw(
      const std::uint8_t* data, std::size_t size, int width, int height, int stride, PixmapFormat format,
      bool mipmap = false
  ) override;
  [[nodiscard]] TextureHandle loadFromPixels(
      const std::uint8_t* data, int width, int height, TextureDataFormat format,
      TextureFilter filter = TextureFilter::Linear, bool mipmap = false
  ) override;
  [[nodiscard]] TextureHandle
  createEmpty(int width, int height, TextureDataFormat format, TextureFilter filter = TextureFilter::Linear) override;
  bool replace(
      TextureHandle& handle, const std::uint8_t* data, int width, int height, TextureDataFormat format,
      TextureFilter filter = TextureFilter::Linear, bool mipmap = false
  ) override;
  bool updateSubImage(
      TextureHandle& handle, const std::uint8_t* data, int x, int y, int width, int height, TextureDataFormat format
  ) override;
  [[nodiscard]] TextureHandle importDmabuf(const DmabufImage& image) override;
  void setFilter(TextureId id, TextureFilter filter) override;
  [[nodiscard]] int submittedWorkFence() override;
  void unload(TextureHandle& handle) override;
  void cleanup() override;
  void abandonGpuResources() noexcept override;

  void probeExtensions() override;
  // Runs before a texture is deleted or gets new pixels, while queued draws can still read it.
  void setBeforeChange(std::function<void(TextureId)> hook) { m_beforeChange = std::move(hook); }

private:
  // The EGL_ANDROID_native_fence_sync fd for the submitted work, or -1.
  [[nodiscard]] int nativeWorkFence();
  TextureHandle uploadPixels(
      const std::uint8_t* data, int width, int height, TextureDataFormat format,
      TextureFilter filter = TextureFilter::Linear, bool mipmap = false
  );
  TextureHandle uploadRgba(const std::uint8_t* data, int width, int height, bool mipmap = false);
  TextureHandle uploadBgra(const std::uint8_t* data, int width, int height, bool mipmap = false);

  std::vector<TextureId> m_textures;
  std::uint64_t m_generation = 0;
  bool m_hasBgraExt = false;
  std::function<void(TextureId)> m_beforeChange;
};
