#pragma once

#include "render/core/texture_handle.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

enum class PixmapFormat {
  RGBA, // Red, Green, Blue, Alpha
  BGRA, // Blue, Green, Red, Alpha
  ARGB, // Alpha, Red, Green, Blue
  RGB,  // Red, Green, Blue (No Alpha)
  BGR   // Blue, Green, Red (No Alpha)
};

enum class TextureDataFormat {
  Alpha,
  LuminanceAlpha,
  Rgba,
};

enum class TextureFilter {
  Nearest,
  Linear,
};

class TextureManager {
public:
  virtual ~TextureManager() = default;

  TextureManager(const TextureManager&) = delete;
  TextureManager& operator=(const TextureManager&) = delete;

  static void setGlobalMipmapsEnabled(bool enabled) { s_mipmapsEnabled = enabled; }
  [[nodiscard]] static bool globalMipmapsEnabled() { return s_mipmapsEnabled; }
  // Unique per GL texture namespace: a handle of another generation names a dead texture.
  [[nodiscard]] virtual std::uint64_t generation() const noexcept { return 0; }

  [[nodiscard]] virtual TextureHandle
  loadFromRgba(const std::uint8_t* data, int width, int height, bool mipmap = false) = 0;
  [[nodiscard]] virtual TextureHandle loadFromRaw(
      const std::uint8_t* data, std::size_t size, int width, int height, int stride, PixmapFormat format,
      bool mipmap = false
  ) = 0;
  [[nodiscard]] virtual TextureHandle loadFromPixels(
      const std::uint8_t* data, int width, int height, TextureDataFormat format,
      TextureFilter filter = TextureFilter::Linear, bool mipmap = false
  ) = 0;
  [[nodiscard]] virtual TextureHandle
  createEmpty(int width, int height, TextureDataFormat format, TextureFilter filter = TextureFilter::Linear) = 0;
  virtual bool replace(
      TextureHandle& handle, const std::uint8_t* data, int width, int height, TextureDataFormat format,
      TextureFilter filter = TextureFilter::Linear, bool mipmap = false
  ) = 0;
  virtual bool updateSubImage(
      TextureHandle& handle, const std::uint8_t* data, int x, int y, int width, int height, TextureDataFormat format
  ) = 0;
  struct DmabufPlane {
    int fd = -1;
    std::uint32_t stride = 0;
    std::uint32_t offset = 0;
  };
  // A dmabuf from another process (the lock helper, a held screen). The fds stay the caller's.
  struct DmabufImage {
    int fd = -1;
    int width = 0;
    int height = 0;
    std::uint32_t fourcc = 0;
    std::uint64_t modifier = 0;
    std::uint32_t stride = 0;
    std::uint32_t offset = 0;
    // The planes after the first one, up to three.
    std::span<const DmabufPlane> morePlanes = {};
  };
  // Wraps the dmabuf without a copy; an invalid handle when the driver cannot import it.
  [[nodiscard]] virtual TextureHandle importDmabuf(const DmabufImage& image) = 0;
  // How every later draw of the texture samples it: Nearest shows its pixels as squares when it is enlarged.
  virtual void setFilter(TextureId id, TextureFilter filter) = 0;
  // A sync_file fd that signals once all GPU work submitted so far is done. -1 when the driver
  // has no EGL_ANDROID_native_fence_sync: that work is then already done. The caller owns the fd.
  [[nodiscard]] virtual int submittedWorkFence() = 0;
  virtual void unload(TextureHandle& handle) = 0;
  virtual void cleanup() = 0;
  // Forget GL names without deleting them. Used after a robust-context reset,
  // when every object in the old share group is already invalid.
  virtual void abandonGpuResources() noexcept = 0;

  virtual void probeExtensions() = 0;

protected:
  TextureManager() = default;

private:
  static inline bool s_mipmapsEnabled = true;
};
