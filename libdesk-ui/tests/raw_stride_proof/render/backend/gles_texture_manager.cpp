#include "render/backend/gles_texture_manager.h"

#include "core/log.h"

#include <GLES2/gl2.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2ext.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

namespace {

  constexpr Logger kLog("texture");
  std::atomic<std::uint64_t> g_nextTextureGeneration{1};

#ifndef GL_BGRA_EXT
  constexpr GLenum GL_BGRA_EXT = 0x80E1;
#endif

  // GL_EXT_unpack_subimage and GLES 3.x expose these identical pixel-store tokens.
  constexpr GLenum kUnpackRowLength = 0x0cf2;
  constexpr GLenum kUnpackSkipRows = 0x0cf3;
  constexpr GLenum kUnpackSkipPixels = 0x0cf4;

  void clearGlErrors();

  class ScopedUnpackRows {
  public:
    explicit ScopedUnpackRows(GLint rowLength) {
      clearGlErrors();
      for (std::size_t i = 0; i < 4; ++i) {
        glGetIntegerv(m_names[i], &m_old[i]);
      }
      if (glGetError() != GL_NO_ERROR) {
        return; // No state was modified.
      }
      m_saved = true;
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      glPixelStorei(kUnpackRowLength, rowLength);
      glPixelStorei(kUnpackSkipRows, 0);
      glPixelStorei(kUnpackSkipPixels, 0);
      m_ready = glGetError() == GL_NO_ERROR;
    }
    [[nodiscard]] bool ready() const noexcept { return m_ready; }
    ~ScopedUnpackRows() {
      if (!m_saved) return;
      for (std::size_t i = 0; i < 4; ++i) {
        glPixelStorei(m_names[i], m_old[i]);
      }
    }
    ScopedUnpackRows(const ScopedUnpackRows&) = delete;
    ScopedUnpackRows& operator=(const ScopedUnpackRows&) = delete;
  private:
    static constexpr GLenum m_names[4] = {GL_UNPACK_ALIGNMENT, kUnpackRowLength, kUnpackSkipRows, kUnpackSkipPixels};
    GLint m_old[4]{};
    bool m_saved = false;
    bool m_ready = false;
  };

  [[nodiscard]] GLuint toGlesTexture(TextureId id) noexcept { return static_cast<GLuint>(id.value()); }

  [[nodiscard]] GLenum toGlesFormat(TextureDataFormat format) noexcept {
    switch (format) {
    case TextureDataFormat::Alpha:
      return GL_ALPHA;
    case TextureDataFormat::LuminanceAlpha:
      return GL_LUMINANCE_ALPHA;
    case TextureDataFormat::Rgba:
      return GL_RGBA;
    }
    return GL_RGBA;
  }

  [[nodiscard]] GLint toGlesFilter(TextureFilter filter) noexcept {
    return filter == TextureFilter::Nearest ? GL_NEAREST : GL_LINEAR;
  }

  [[nodiscard]] GLint toGlesMipmapFilter(TextureFilter filter) noexcept {
    return filter == TextureFilter::Nearest ? GL_NEAREST_MIPMAP_NEAREST : GL_LINEAR_MIPMAP_LINEAR;
  }

  // Drops errors raised before the call we are about to check. Bounded because a robust context that
  // has been lost keeps reporting GL_CONTEXT_LOST, which would hang an unbounded drain.
  void clearGlErrors() {
    constexpr int kMaxDrain = 32;
    for (int i = 0; i < kMaxDrain && glGetError() != GL_NO_ERROR; ++i) {
    }
  }

  // Uploads level 0 and reports whether the driver accepted it. GLES2 requires internal format and
  // format to be equal, so both come from `format`.
  [[nodiscard]] bool
  texImage2dChecked(GLenum format, int width, int height, const std::uint8_t* data, const char* what) {
    clearGlErrors();
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), width, height, 0, format, GL_UNSIGNED_BYTE, data);
    if (const GLenum err = glGetError(); err != GL_NO_ERROR) {
      kLog.warn("glTexImage2D failed for {}x{} {} texture (format=0x{:x}): 0x{:x}", width, height, what, format, err);
      return false;
    }
    return true;
  }

} // namespace

GlesTextureManager::GlesTextureManager() : m_generation(g_nextTextureGeneration.fetch_add(1)) {}

GlesTextureManager::~GlesTextureManager() { cleanup(); }

TextureHandle GlesTextureManager::loadFromRgba(const std::uint8_t* data, int width, int height, bool mipmap) {
  if (data == nullptr || width <= 0 || height <= 0) {
    return {};
  }
  return uploadRgba(data, width, height, mipmap);
}

TextureHandle GlesTextureManager::loadFromPixels(
    const std::uint8_t* data, int width, int height, TextureDataFormat format, TextureFilter filter, bool mipmap
) {
  if (data == nullptr || width <= 0 || height <= 0) {
    return {};
  }
  return uploadPixels(data, width, height, format, filter, mipmap);
}

TextureHandle GlesTextureManager::createEmpty(int width, int height, TextureDataFormat format, TextureFilter filter) {
  if (width <= 0 || height <= 0) {
    return {};
  }
  return uploadPixels(nullptr, width, height, format, filter, false);
}

TextureHandle GlesTextureManager::loadFromRaw(
    const std::uint8_t* data, std::size_t size, int width, int height, int stride, PixmapFormat format, bool mipmap
) {
  if (data == nullptr || size == 0 || width <= 0 || height <= 0) {
    return {};
  }

  const std::size_t channels = (format == PixmapFormat::RGB || format == PixmapFormat::BGR) ? 3U : 4U;
  const auto widthSize = static_cast<std::size_t>(width);
  const auto heightSize = static_cast<std::size_t>(height);
  const std::size_t minStride = widthSize * channels;
  const std::size_t actualStride = stride > 0 ? static_cast<std::size_t>(stride) : minStride;
  if (actualStride < minStride) {
    kLog.warn("raw pixmap stride too small: width={} channels={} stride={}", width, channels, stride);
    return {};
  }

  const std::size_t requiredSize = (heightSize - 1U) * actualStride + minStride;
  if (size < requiredSize) {
    kLog.warn(
        "raw pixmap buffer too small: width={} height={} stride={} have={} need={}", width, height, stride, size,
        requiredSize
    );
    return {};
  }

  const std::size_t widthBytes4 = static_cast<std::size_t>(width) * 4U;

  if (format == PixmapFormat::RGBA && actualStride == widthBytes4) {
    return uploadRgba(data, width, height, mipmap);
  }

  if (m_hasUnpackRowLength && actualStride > widthBytes4 && actualStride % 4U == 0
      && actualStride <= size / heightSize
      && (format == PixmapFormat::RGBA || (format == PixmapFormat::BGRA && m_hasBgraExt))) {
    ScopedUnpackRows rows(static_cast<GLint>(actualStride / 4U));
    if (rows.ready()) {
      if (format == PixmapFormat::RGBA) {
        return uploadRgba(data, width, height, mipmap);
      }
      return uploadBgra(data, width, height, mipmap);
    }
    // A faulty driver may advertise the extension but reject the state. Restore then use the old repack.
  }

  if (format == PixmapFormat::BGRA && m_hasBgraExt) {
    if (actualStride == widthBytes4) {
      return uploadBgra(data, width, height, mipmap);
    }
    std::vector<std::uint8_t> tight(widthBytes4 * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y) {
      const auto row = static_cast<std::size_t>(y);
      std::memcpy(tight.data() + row * widthBytes4, data + row * actualStride, widthBytes4);
    }
    return uploadBgra(tight.data(), width, height, mipmap);
  }

  if (format == PixmapFormat::RGBA) {
    std::vector<std::uint8_t> tight(widthBytes4 * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y) {
      const auto row = static_cast<std::size_t>(y);
      std::memcpy(tight.data() + row * widthBytes4, data + row * actualStride, widthBytes4);
    }
    return uploadRgba(tight.data(), width, height, mipmap);
  }

  const std::size_t pixelCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  std::vector<std::uint8_t> rgba(pixelCount * 4);

  for (int y = 0; y < height; ++y) {
    const auto row = static_cast<std::size_t>(y);
    const std::uint8_t* srcRow = data + row * actualStride;
    std::uint8_t* dstRow = rgba.data() + row * widthSize * 4U;

    for (int x = 0; x < width; ++x) {
      const std::uint8_t* s = srcRow + (static_cast<std::size_t>(x) * channels);
      std::uint8_t* d = dstRow + static_cast<std::size_t>(x) * 4U;

      switch (format) {
      case PixmapFormat::BGRA:
        d[0] = s[2];
        d[1] = s[1];
        d[2] = s[0];
        d[3] = s[3];
        break;
      case PixmapFormat::ARGB:
        d[0] = s[1];
        d[1] = s[2];
        d[2] = s[3];
        d[3] = s[0];
        break;
      case PixmapFormat::RGB:
        d[0] = s[0];
        d[1] = s[1];
        d[2] = s[2];
        d[3] = 255;
        break;
      case PixmapFormat::BGR:
        d[0] = s[2];
        d[1] = s[1];
        d[2] = s[0];
        d[3] = 255;
        break;
      default:
        break;
      }
    }
  }

  return uploadRgba(rgba.data(), width, height, mipmap);
}

TextureHandle GlesTextureManager::importDmabuf(const DmabufImage& image) {
  static const auto createImage = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
  static const auto destroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  static const auto targetTexture =
      reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
  const EGLDisplay display = eglGetCurrentDisplay();
  if (createImage == nullptr || destroyImage == nullptr || targetTexture == nullptr || display == EGL_NO_DISPLAY
      || image.fd < 0 || image.width <= 0 || image.height <= 0) {
    return {};
  }
  const EGLint attributes[] = {
      EGL_WIDTH,
      image.width,
      EGL_HEIGHT,
      image.height,
      EGL_LINUX_DRM_FOURCC_EXT,
      static_cast<EGLint>(image.fourcc),
      EGL_DMA_BUF_PLANE0_FD_EXT,
      image.fd,
      EGL_DMA_BUF_PLANE0_OFFSET_EXT,
      static_cast<EGLint>(image.offset),
      EGL_DMA_BUF_PLANE0_PITCH_EXT,
      static_cast<EGLint>(image.stride),
      EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
      static_cast<EGLint>(image.modifier & 0xFFFFFFFFU),
      EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,
      static_cast<EGLint>(image.modifier >> 32),
      EGL_NONE,
  };
  const EGLImageKHR eglImage = createImage(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes);
  if (eglImage == EGL_NO_IMAGE_KHR) {
    kLog.warn("dmabuf import failed (EGL error 0x{:04x})", static_cast<unsigned>(eglGetError()));
    return {};
  }
  while (glGetError() != GL_NO_ERROR) {
  }
  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  targetTexture(GL_TEXTURE_2D, eglImage);
  // The texture keeps the buffer alive; the image is only the handle used to bind it.
  destroyImage(display, eglImage);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (glGetError() != GL_NO_ERROR) {
    glDeleteTextures(1, &tex);
    return {};
  }
  m_textures.emplace_back(tex);
  return TextureHandle{
      .id = TextureId{tex},
      .width = image.width,
      .height = image.height,
      .sourceWidth = image.width,
      .sourceHeight = image.height,
      .generation = m_generation,
  };
}

int GlesTextureManager::submittedWorkFence() {
  const int fd = nativeWorkFence();
  if (fd < 0) {
    // No fence to hand out: wait here, so the caller may release what the submitted work samples at once.
    glFinish();
  }
  return fd;
}

int GlesTextureManager::nativeWorkFence() {
  static const auto createSync = reinterpret_cast<PFNEGLCREATESYNCKHRPROC>(eglGetProcAddress("eglCreateSyncKHR"));
  static const auto destroySync = reinterpret_cast<PFNEGLDESTROYSYNCKHRPROC>(eglGetProcAddress("eglDestroySyncKHR"));
  static const auto dupFence =
      reinterpret_cast<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>(eglGetProcAddress("eglDupNativeFenceFDANDROID"));
  const EGLDisplay display = eglGetCurrentDisplay();
  if (createSync == nullptr || destroySync == nullptr || dupFence == nullptr || display == EGL_NO_DISPLAY) {
    return -1;
  }
  static const bool supported = [display] {
    const char* extensions = eglQueryString(display, EGL_EXTENSIONS);
    return extensions != nullptr && std::strstr(extensions, "EGL_ANDROID_native_fence_sync") != nullptr;
  }();
  if (!supported) {
    return -1;
  }
  const EGLSyncKHR sync = createSync(display, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
  if (sync == EGL_NO_SYNC_KHR) {
    return -1;
  }
  // The fence fd exists only once the fence command reaches the kernel.
  glFlush();
  const int fd = dupFence(display, sync);
  destroySync(display, sync);
  return fd == EGL_NO_NATIVE_FENCE_FD_ANDROID ? -1 : fd;
}

void GlesTextureManager::unload(TextureHandle& handle) {
  if (handle.id != 0) {
    const auto it = std::ranges::find(m_textures, handle.id);
    if (handle.generation == m_generation && it != m_textures.end()) {
      if (m_beforeChange) {
        m_beforeChange(handle.id);
      }
      GLuint texture = toGlesTexture(handle.id);
      glDeleteTextures(1, &texture);
      m_textures.erase(it);
    }
    handle = {};
  }
}

bool GlesTextureManager::replace(
    TextureHandle& handle, const std::uint8_t* data, int width, int height, TextureDataFormat format,
    TextureFilter filter, bool mipmap
) {
  TextureHandle next = loadFromPixels(data, width, height, format, filter, mipmap);
  if (next.id == 0) {
    return false;
  }
  unload(handle);
  handle = next;
  return true;
}

bool GlesTextureManager::updateSubImage(
    TextureHandle& handle, const std::uint8_t* data, int x, int y, int width, int height, TextureDataFormat format
) {
  if (handle.id == 0
      || handle.generation != m_generation
      || data == nullptr
      || x < 0
      || y < 0
      || width <= 0
      || height <= 0
      || x + width > handle.width
      || y + height > handle.height) {
    return false;
  }

  if (m_beforeChange) {
    m_beforeChange(handle.id);
  }
  const GLenum glFormat = toGlesFormat(format);
  glBindTexture(GL_TEXTURE_2D, toGlesTexture(handle.id));
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  clearGlErrors();
  glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, width, height, glFormat, GL_UNSIGNED_BYTE, data);
  if (const GLenum err = glGetError(); err != GL_NO_ERROR) {
    kLog.warn("glTexSubImage2D failed for {}x{} at {},{} (format=0x{:x}): 0x{:x}", width, height, x, y, glFormat, err);
    return false;
  }
  return true;
}

void GlesTextureManager::cleanup() {
  if (!m_textures.empty()) {
    std::vector<GLuint> textures;
    textures.reserve(m_textures.size());
    for (TextureId texture : m_textures) {
      textures.push_back(toGlesTexture(texture));
    }
    glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
    m_textures.clear();
  }
}

void GlesTextureManager::abandonGpuResources() noexcept {
  m_textures.clear();
  m_generation = g_nextTextureGeneration.fetch_add(1);
}

void GlesTextureManager::probeExtensions() {
  const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
  const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  m_hasUnpackRowLength = (version != nullptr && std::strstr(version, "OpenGL ES 3.") != nullptr)
      || (ext != nullptr && std::strstr(ext, "GL_EXT_unpack_subimage") != nullptr);
  if (ext != nullptr && std::strstr(ext, "GL_EXT_texture_format_BGRA8888") != nullptr) {
    m_hasBgraExt = true;
  }
}

TextureHandle GlesTextureManager::uploadBgra(const std::uint8_t* data, int width, int height, bool mipmap) {
  mipmap = mipmap && globalMipmapsEnabled();
  GLuint tex = 0;
  glGenTextures(1, &tex);
  if (tex == 0) {
    kLog.warn("glGenTextures failed for {}x{} BGRA texture", width, height);
    return {};
  }
  glBindTexture(GL_TEXTURE_2D, tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  if (!texImage2dChecked(GL_BGRA_EXT, width, height, data, "BGRA")) {
    glDeleteTextures(1, &tex);
    return {};
  }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (mipmap) {
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  } else {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

  m_textures.emplace_back(tex);
  return TextureHandle{
      .id = TextureId{tex},
      .width = width,
      .height = height,
      .sourceWidth = width,
      .sourceHeight = height,
      .generation = m_generation,
  };
}

TextureHandle GlesTextureManager::uploadRgba(const std::uint8_t* data, int width, int height, bool mipmap) {
  return uploadPixels(data, width, height, TextureDataFormat::Rgba, TextureFilter::Linear, mipmap);
}

TextureHandle GlesTextureManager::uploadPixels(
    const std::uint8_t* data, int width, int height, TextureDataFormat format, TextureFilter filter, bool mipmap
) {
  mipmap = mipmap && globalMipmapsEnabled();
  GLuint tex = 0;
  glGenTextures(1, &tex);
  if (tex == 0) {
    kLog.warn("glGenTextures failed for {}x{} texture", width, height);
    return {};
  }
  glBindTexture(GL_TEXTURE_2D, tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

  const GLenum glFormat = toGlesFormat(format);
  if (!texImage2dChecked(glFormat, width, height, data, "pixel")) {
    glDeleteTextures(1, &tex);
    return {};
  }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (mipmap) {
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, toGlesMipmapFilter(filter));
  } else {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, toGlesFilter(filter));
  }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, toGlesFilter(filter));

  m_textures.emplace_back(tex);
  return TextureHandle{
      .id = TextureId{tex},
      .width = width,
      .height = height,
      .sourceWidth = width,
      .sourceHeight = height,
      .generation = m_generation,
  };
}
