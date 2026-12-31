#include "render/backend/gles_render_backend.h"
#include "core/sys/sys.h"

#include "core/log.h"
#include "core/scoped_timer.h"
#include "render/backend/gles_framebuffer.h"
#include "render/core/shader_program.h"
#include "render/core/startup_metrics.h"
#include "render/core/texture_manager.h"
#include "render/gl_shared_context.h"
#include "render/render_target.h"

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <vector>
#include <cmath>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

  constexpr Logger kLog("render");
  constexpr float kSlowRenderOperationDebugMs = 50.0F;
  constexpr float kSlowRenderOperationWarnMs = 1000.0F;
  bool g_backendInfoLogged = false;
  bool g_capabilitiesVerified = false;

  constexpr char kFullscreenVertexShader[] = R"(
precision highp float;
attribute vec2 a_position;
varying vec2 v_texcoord;

void main() {
    v_texcoord = a_position;
    vec2 ndc = a_position * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);
}
)";

  constexpr char kFullscreenTextureFragmentShader[] = R"(
precision highp float;
uniform sampler2D u_texture;
uniform float u_flipY;
varying vec2 v_texcoord;

void main() {
    vec2 uv = v_texcoord;
    if (u_flipY > 0.5) {
        uv.y = 1.0 - uv.y;
    }
    gl_FragColor = texture2D(u_texture, uv);
}
)";

  constexpr char kFullscreenTintFragmentShader[] = R"(
precision mediump float;
uniform vec4 u_color;
varying vec2 v_texcoord;

void main() {
    gl_FragColor = u_color;
}
)";

  const char* safeCString(const char* value) { return value != nullptr ? value : "unknown"; }

  std::string eglErrorDetail(EGLint error) {
    if (error == EGL_SUCCESS) {
      return "no EGL error reported";
    }
    return std::format("EGL error 0x{:04x}", static_cast<unsigned>(error));
  }

  bool hasGlExtension(std::string_view name) {
    const char* extensions = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    if (extensions == nullptr || name.empty()) {
      return false;
    }

    const std::string_view list(extensions);
    std::size_t pos = 0;
    while (pos < list.size()) {
      while (pos < list.size() && list[pos] == ' ') {
        ++pos;
      }
      const std::size_t end = list.find(' ', pos);
      const std::string_view token = list.substr(pos, end == std::string_view::npos ? list.size() - pos : end - pos);
      if (token == name) {
        return true;
      }
      if (end == std::string_view::npos) {
        break;
      }
      pos = end + 1;
    }
    return false;
  }

  // Major version from a GLES GL_VERSION string ("OpenGL ES 3.2 Mesa 26.1.6"); 0 when unparseable.
  int glesMajorVersion() {
    const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    if (version == nullptr) {
      return 0;
    }
    constexpr std::string_view kPrefix = "OpenGL ES ";
    const std::string_view text(version);
    const std::size_t start = text.find(kPrefix);
    if (start == std::string_view::npos) {
      return 0;
    }
    int major = 0;
    const auto parsed = std::from_chars(text.data() + start + kPrefix.size(), text.data() + text.size(), major);
    return parsed.ec == std::errc{} ? major : 0;
  }

  bool hasFragmentHighPrecision() {
    std::array<GLint, 2> range{};
    GLint precision = 0;
    glGetShaderPrecisionFormat(GL_FRAGMENT_SHADER, GL_HIGH_FLOAT, range.data(), &precision);
    return precision != 0;
  }

  // The shaders are GLSL ES 1.00 but lean on features ES 2.0 leaves optional. Probe them up front
  // so an unsupported driver names the missing capability, instead of surfacing a raw compile log
  // from whichever program happens to draw first.
  void verifyRequiredGlCapabilities() {
    if (g_capabilitiesVerified) {
      return;
    }
    g_capabilitiesVerified = true;
    if (glesMajorVersion() >= 3) {
      return; // ES 3.0 makes all of the below core.
    }

    std::string missing;
    const auto require = [&missing](bool supported, std::string_view feature) {
      if (supported) {
        return;
      }
      if (!missing.empty()) {
        missing += "; ";
      }
      missing += feature;
    };
    require(hasGlExtension("GL_OES_standard_derivatives"), "GL_OES_standard_derivatives (rounded-rect antialiasing)");
    require(hasFragmentHighPrecision(), "highp float in fragment shaders (declared by every shader)");
    if (!missing.empty()) {
      throw std::runtime_error(
          std::format(
              R"(GPU driver is missing OpenGL ES features Andromeda requires: {} [renderer="{}" version="{}"])", missing,
              safeCString(reinterpret_cast<const char*>(glGetString(GL_RENDERER))),
              safeCString(reinterpret_cast<const char*>(glGetString(GL_VERSION)))
          )
      );
    }

    // Wallpapers upload with mipmaps, which ES 2.0 rejects on non-power-of-two textures without
    // this extension: the texture is incomplete and renders black.
    if (TextureManager::globalMipmapsEnabled() && !hasGlExtension("GL_OES_texture_npot")) {
      kLog.warn(
          "GPU driver lacks GL_OES_texture_npot; mipmapped non-power-of-two textures will not render. "
          "Set disable_mipmaps = true under [shell]"
      );
    }
  }

  bool isCurrentEglSurface(EGLDisplay display, EGLSurface surface) {
    if (display == EGL_NO_DISPLAY || surface == EGL_NO_SURFACE || eglGetCurrentDisplay() != display) {
      return false;
    }
    return eglGetCurrentSurface(EGL_DRAW) == surface || eglGetCurrentSurface(EGL_READ) == surface;
  }

  class GlesSurfaceTarget final : public RenderSurfaceTarget {
  public:
    GlesSurfaceTarget(EGLDisplay display, EGLConfig config, std::unique_ptr<NativeEglWindow> window)
        : m_display(display), m_config(config), m_window(std::move(window)) {}
    ~GlesSurfaceTarget() override { destroy(); }

    GlesSurfaceTarget(const GlesSurfaceTarget&) = delete;
    GlesSurfaceTarget& operator=(const GlesSurfaceTarget&) = delete;

    void resize(std::uint32_t bufferWidth, std::uint32_t bufferHeight) override {
      if (bufferWidth == 0
          || bufferHeight == 0
          || m_window == nullptr
          || m_display == EGL_NO_DISPLAY
          || m_config == nullptr) {
        return;
      }

      void* const nativeWindow = m_window->resize(bufferWidth, bufferHeight);
      if (nativeWindow == nullptr) {
        return;
      }

      if (m_surface == EGL_NO_SURFACE) {
        m_surface =
            eglCreateWindowSurface(m_display, m_config, reinterpret_cast<EGLNativeWindowType>(nativeWindow), nullptr);
        if (m_surface == EGL_NO_SURFACE && !m_createFailureLogged) {
          const EGLint error = eglGetError();
          kLog.warn("eglCreateWindowSurface failed ({}); will retry before rendering", eglErrorDetail(error));
          m_createFailureLogged = true;
        } else if (m_surface != EGL_NO_SURFACE) {
          m_createFailureLogged = false;
        }
      }
    }

    void destroy() override {
      releaseBuffers();
      m_window.reset();
    }

    bool releaseBuffers() override {
      if (m_surface == EGL_NO_SURFACE) {
        return false;
      }
      {
        if (isCurrentEglSurface(m_display, m_surface)) {
          const EGLContext currentContext = eglGetCurrentContext();
          if (currentContext != EGL_NO_CONTEXT
              && eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, currentContext) != EGL_TRUE) {
            const EGLint error = eglGetError();
            kLog.warn("eglMakeCurrent(EGL_NO_SURFACE) before surface destroy failed ({})", eglErrorDetail(error));
            if (eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) != EGL_TRUE) {
              const EGLint releaseError = eglGetError();
              kLog.warn(
                  "eglMakeCurrent(EGL_NO_CONTEXT) before surface destroy failed ({})", eglErrorDetail(releaseError)
              );
            }
          }
        }
        eglDestroySurface(m_display, m_surface);
        m_surface = EGL_NO_SURFACE;
        m_swapIntervalSet = false;
        // Mesa's context frees a destroyed surface's buffers only when it is made current again.
        if (const EGLContext context = eglGetCurrentContext(); context != EGL_NO_CONTEXT) {
          const EGLSurface draw = eglGetCurrentSurface(EGL_DRAW);
          const EGLSurface read = eglGetCurrentSurface(EGL_READ);
          if (eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) != EGL_TRUE
              || eglMakeCurrent(m_display, draw, read, context) != EGL_TRUE) {
            kLog.warn("eglMakeCurrent after surface destroy failed ({})", eglErrorDetail(eglGetError()));
          }
        }
      }
      return true;
    }

    [[nodiscard]] bool isReady() const noexcept override { return m_surface != EGL_NO_SURFACE; }
    [[nodiscard]] EGLSurface eglSurface() const noexcept { return m_surface; }
    [[nodiscard]] bool swapIntervalSet() const noexcept { return m_swapIntervalSet; }
    void markSwapIntervalSet() noexcept { m_swapIntervalSet = true; }

  private:
    EGLDisplay m_display = EGL_NO_DISPLAY;
    EGLConfig m_config = nullptr;
    std::unique_ptr<NativeEglWindow> m_window;
    EGLSurface m_surface = EGL_NO_SURFACE;
    bool m_createFailureLogged = false;
    bool m_swapIntervalSet = false;
  };

  // Owns an FBO that stands in for the window buffer; created in the first frame, when the context is current.
  class GlesOffscreenTarget final : public RenderSurfaceTarget {
  public:
    explicit GlesOffscreenTarget(TextureManager& textures) : m_textures(textures) {}
    ~GlesOffscreenTarget() override { destroy(); }

    GlesOffscreenTarget(const GlesOffscreenTarget&) = delete;
    GlesOffscreenTarget& operator=(const GlesOffscreenTarget&) = delete;

    void resize(std::uint32_t bufferWidth, std::uint32_t bufferHeight) override {
      m_width = bufferWidth;
      m_height = bufferHeight;
    }
    void destroy() override {
      m_framebuffer.destroy();
      m_hasFrame = false;
    }
    [[nodiscard]] bool isReady() const noexcept override { return m_width > 0 && m_height > 0; }

    // Binds the FBO, recreating it after a resize. Needs the context current.
    bool bind() {
      if (!m_framebuffer.valid() || m_framebuffer.width() != m_width || m_framebuffer.height() != m_height) {
        m_hasFrame = false;
        if (!m_framebuffer.create(m_textures, m_width, m_height)) {
          return false;
        }
      }
      m_framebuffer.bind();
      return true;
    }
    // Buffer age 1 once a frame exists: the FBO keeps its pixels between frames.
    [[nodiscard]] int age() const noexcept { return m_hasFrame ? 1 : 0; }
    void markFrame() noexcept { m_hasFrame = true; }
    void markFrameInvalid() noexcept { m_hasFrame = false; }
    [[nodiscard]] bool hasFrame() const noexcept { return m_hasFrame; }
    [[nodiscard]] TextureId colorTexture() const noexcept { return m_framebuffer.colorTexture(); }

  private:
    TextureManager& m_textures;
    GlesFramebuffer m_framebuffer;
    std::uint32_t m_width = 0;
    std::uint32_t m_height = 0;
    bool m_hasFrame = false;
  };

  GlesOffscreenTarget* glesOffscreenTarget(RenderTarget& target) {
    return dynamic_cast<GlesOffscreenTarget*>(target.surfaceTarget());
  }

  GlesSurfaceTarget& glesSurfaceTarget(RenderTarget& target) {
    auto* surface = dynamic_cast<GlesSurfaceTarget*>(target.surfaceTarget());
    if (surface == nullptr || !surface->isReady()) {
      throw std::runtime_error("GLES backend received an incompatible or unready surface target");
    }
    return *surface;
  }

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

} // namespace

void GlesRenderBackend::initialize(GlSharedContext& shared) {
  m_shared = &shared;
  m_display = shared.display();
  m_config = shared.config();

  m_context = shared.acquireRenderContext(m_ownsContext);
  if (m_context == EGL_NO_CONTEXT) {
    throw std::runtime_error(
        std::format("eglCreateContext failed (EGL error 0x{:04x})", static_cast<unsigned>(eglGetError()))
    );
  }

  // Make context current (surfaceless) so GL resources can be created eagerly.
  if (!makeCurrentNoSurface()) {
    throw std::runtime_error("new render context could not be made current");
  }

  const std::string_view extensions = safeCString(eglQueryString(m_display, EGL_EXTENSIONS));
  const auto hasExtension = [extensions](std::string_view name) {
    for (std::size_t at = extensions.find(name); at != std::string_view::npos; at = extensions.find(name, at + 1)) {
      const std::size_t end = at + name.size();
      if ((at == 0 || extensions[at - 1] == ' ') && (end == extensions.size() || extensions[end] == ' ')) {
        return true;
      }
    }
    return false;
  };
  m_bufferAge = hasExtension("EGL_EXT_buffer_age");
  if (hasExtension("EGL_KHR_swap_buffers_with_damage")) {
    m_swapWithDamage =
        reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(eglGetProcAddress("eglSwapBuffersWithDamageKHR"));
  } else if (hasExtension("EGL_EXT_swap_buffers_with_damage")) {
    m_swapWithDamage =
        reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(eglGetProcAddress("eglSwapBuffersWithDamageEXT"));
  }

  if (!g_backendInfoLogged) {
    kLog.info(
        R"(EGL vendor="{}" version="{}" APIs="{}")", safeCString(eglQueryString(m_display, EGL_VENDOR)),
        safeCString(eglQueryString(m_display, EGL_VERSION)), safeCString(eglQueryString(m_display, EGL_CLIENT_APIS))
    );
    kLog.info(
        R"(OpenGL ES vendor="{}" renderer="{}" version="{}")",
        safeCString(reinterpret_cast<const char*>(glGetString(GL_VENDOR))),
        safeCString(reinterpret_cast<const char*>(glGetString(GL_RENDERER))),
        safeCString(reinterpret_cast<const char*>(glGetString(GL_VERSION)))
    );
    g_backendInfoLogged = true;
  }

  verifyRequiredGlCapabilities();
  forgetContextState();
}

bool GlesRenderBackend::makeCurrentNoSurface() {
  flushBatches();
  if (m_display == EGL_NO_DISPLAY || m_context == EGL_NO_CONTEXT) {
    return false;
  }

  // Texture work requested while rendering can use the context's current draw
  // surface. Rebinding it surfacelessly here would detach that surface before
  // the frame's trailing eglSwapBuffers. A context belongs to one display, so the
  // context alone proves the display; each eglGetCurrent* is a getpid syscall in libglvnd.
  if (eglGetCurrentContext() == m_context) {
    return true;
  }

  if (eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_context) != EGL_TRUE) {
    // Genuine context loss (e.g. NVIDIA video-memory purge on resume) makes this fail. Skip the
    // GPU work rather than throwing across the C ABI; graphicsResetStatus() drives the rebuild.
    kLog.warn("eglMakeCurrent(EGL_NO_SURFACE) failed ({}); skipping GPU work", eglErrorDetail(eglGetError()));
    return false;
  }
  return true;
}

bool GlesRenderBackend::makeCurrent(RenderTarget& target) {
  flushBatches();
  if (auto* offscreen = glesOffscreenTarget(target); offscreen != nullptr) {
    return offscreen->isReady() && makeCurrentNoSurface() && offscreen->bind();
  }
  // Before the first frame, while parked or after teardown the window has no EGL surface: nothing can be drawn to it,
  // but textures can still be made.
  if (!target.isReady()) {
    (void)makeCurrentNoSurface();
    return false;
  }
  auto& surface = glesSurfaceTarget(target);
  if (eglGetCurrentContext() == m_context
      && eglGetCurrentSurface(EGL_DRAW) == surface.eglSurface()
      && eglGetCurrentSurface(EGL_READ) == surface.eglSurface()) {
    return true;
  }

  const auto start = std::chrono::steady_clock::now();
  if (eglMakeCurrent(m_display, surface.eglSurface(), surface.eglSurface(), m_context) != EGL_TRUE) {
    // Same teardown hazard as endFrame's swap: the surface can be invalidated by
    // the compositor and eglMakeCurrent returns EGL_FALSE. Skip the frame rather
    // than killing the shell; genuine context loss is caught via graphicsResetStatus().
    kLog.warn("eglMakeCurrent failed ({}); skipping frame", eglErrorDetail(eglGetError()));
    return false;
  }
  float ms = elapsedSince(start);
  logSlowRenderOperation(ms, "eglMakeCurrent took {:.1F}ms", ms);

  // Non-blocking swap: pacing is driven by wl_surface.frame callbacks, not by
  // eglSwapBuffers. Default interval=1 can block indefinitely when the
  // compositor holds our buffer.
  if (!surface.swapIntervalSet()) {
    const auto intervalStart = std::chrono::steady_clock::now();
    eglSwapInterval(m_display, 0);
    surface.markSwapIntervalSet();
    ms = elapsedSince(intervalStart);
    logSlowRenderOperation(ms, "eglSwapInterval(0) took {:.1F}ms", ms);
  }
  return true;
}

namespace {
  std::chrono::steady_clock::time_point g_frameBegin;
} // namespace

// Timestamps per frame, read back kSlots frames later so the CPU never waits on the GPU. Each mark starts an
// interval of one kind of GPU work that lasts until the next mark.
struct GpuSplitTimer {
  enum Kind : std::uint8_t {
    kSetup,
    kGridFill,
    kGridBackgrounds,
    kGridText,
    kGridAll,
    kClear,
    kFills,
    kRects,
    kImage,
    kGlyph,
    kSpinner,
    kEffect,
    kScene,
    kFullscreen,
    kBlur,
    kOtherDraw,
    kKinds
  };
  static constexpr std::array<std::string_view, kKinds> kNames{"setup",    "grid-fill",  "grid-bg", "grid-text",
                                                               "grid-all", "clear",      "fills",   "rects",
                                                               "image",    "glyph",      "spinner", "effect",
                                                               "scene",    "fullscreen", "blur",    "other"};
  static constexpr std::size_t kSlots = 4;
  struct Mark {
    GLuint query;
    Kind kind;
  };
  PFNGLGENQUERIESEXTPROC gen = nullptr;
  PFNGLDELETEQUERIESEXTPROC del = nullptr;
  PFNGLQUERYCOUNTEREXTPROC counter = nullptr;
  PFNGLGETQUERYOBJECTIVEXTPROC available = nullptr;
  PFNGLGETQUERYOBJECTUI64VEXTPROC result = nullptr;
  std::array<std::vector<Mark>, kSlots> slots;
  std::array<std::vector<GLuint>, kSlots> pools;
  std::size_t frame = 0;
  bool open = false;

  static Kind gridKind(std::uint8_t phases) {
    switch (phases) {
    case kTerminalGridFill: return kGridFill;
    case kTerminalGridBackgrounds: return kGridBackgrounds;
    case kTerminalGridText: return kGridText;
    default: return kGridAll;
    }
  }

  void mark(Kind kind) {
    if (!open) {
      return;
    }
    auto& pool = pools[frame % kSlots];
    auto& marks = slots[frame % kSlots];
    if (marks.size() == pool.size()) {
      GLuint id = 0;
      gen(1, &id);
      pool.push_back(id);
    }
    counter(pool[marks.size()], GL_TIMESTAMP_EXT);
    marks.push_back({pool[marks.size()], kind});
  }

  void begin() {
    auto& marks = slots[frame % kSlots];
    if (!marks.empty()) {
      GLint ready = 0;
      available(marks.back().query, GL_QUERY_RESULT_AVAILABLE_EXT, &ready);
      if (ready != 0) {
        report(marks);
      }
      marks.clear();
    }
    open = true;
    mark(kSetup);
  }

  void end() {
    if (open) {
      mark(kSetup);
      open = false;
      ++frame;
    }
  }

  void report(const std::vector<Mark>& marks) const {
    std::array<double, kKinds> ms{};
    GLuint64 first = 0;
    GLuint64 prev = 0;
    for (std::size_t i = 0; i < marks.size(); ++i) {
      GLuint64 t = 0;
      result(marks[i].query, GL_QUERY_RESULT_EXT, &t);
      if (i == 0) {
        first = t;
      } else {
        ms[marks[i - 1].kind] += static_cast<double>(t - prev) / 1e6;
      }
      prev = t;
    }
    std::string line = std::format("gpu-split total={:.3F}", static_cast<double>(prev - first) / 1e6);
    for (std::size_t k = 0; k < kKinds; ++k) {
      if (ms[k] >= 0.0005) {
        line += std::format(" {}={:.3F}", kNames[k], ms[k]);
      }
    }
    kLog.info("{}", line);
  }

  void destroy() {
    for (auto& pool : pools) {
      if (!pool.empty()) {
        del(static_cast<GLsizei>(pool.size()), pool.data());
      }
      pool.clear();
    }
    for (auto& marks : slots) {
      marks.clear();
    }
    open = false;
  }
};

GlesRenderBackend::~GlesRenderBackend() { cleanup(); }

GlesRenderBackend::GlesRenderBackend() {
  m_textureManager.setBeforeChange([this](TextureId texture) {
    if (m_batches.uses(texture)) {
      flushBatches();
    }
  });
}

void GlesRenderBackend::gpuMark(std::uint8_t kind) {
  if (m_gpuTimer) {
    m_gpuTimer->mark(static_cast<GpuSplitTimer::Kind>(kind));
  }
}

bool GlesRenderBackend::beginFrame(RenderTarget& target) {
  g_frameBegin = std::chrono::steady_clock::now();
  flushBatches();
  if (!makeCurrent(target)) {
    return false;
  }

  setViewport(target.bufferWidth(), target.bufferHeight());
  setBlendMode(RenderBlendMode::PremultipliedAlpha);
  disableScissor();
  m_roundedClips.clear();
  ShaderProgram::setClips({});
  m_clipMaskUsed = false;
  m_clipMaskFailed = false;
  if (noctalia::profiling::enabled() && glesOffscreenTarget(target) == nullptr) {
    if (!m_gpuTimer && hasGlExtension("GL_EXT_disjoint_timer_query")) {
      auto timer = std::make_unique<GpuSplitTimer>();
      timer->gen = reinterpret_cast<PFNGLGENQUERIESEXTPROC>(eglGetProcAddress("glGenQueriesEXT"));
      timer->del = reinterpret_cast<PFNGLDELETEQUERIESEXTPROC>(eglGetProcAddress("glDeleteQueriesEXT"));
      timer->counter = reinterpret_cast<PFNGLQUERYCOUNTEREXTPROC>(eglGetProcAddress("glQueryCounterEXT"));
      timer->available = reinterpret_cast<PFNGLGETQUERYOBJECTIVEXTPROC>(eglGetProcAddress("glGetQueryObjectivEXT"));
      timer->result = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VEXTPROC>(eglGetProcAddress("glGetQueryObjectui64vEXT"));
      m_gpuTimer = std::move(timer);
    }
    if (m_gpuTimer) {
      m_gpuTimer->begin();
    }
  }
  return true;
}

int GlesRenderBackend::bufferAge(RenderTarget& target) {
  if (const auto* offscreen = glesOffscreenTarget(target); offscreen != nullptr) {
    return offscreen->age();
  }
  if (!m_bufferAge) {
    return 0;
  }
  EGLint age = 0;
  if (eglQuerySurface(m_display, glesSurfaceTarget(target).eglSurface(), EGL_BUFFER_AGE_EXT, &age) != EGL_TRUE) {
    return 0;
  }
  return age;
}

bool GlesRenderBackend::submitDraws() {
  flushBatches();
  if (m_gpuTimer) {
    m_gpuTimer->end();
  }
  if (!m_clipMaskUsed) {
    m_clipMask.releaseImages();
  }
  if (m_clipMaskFailed) {
    m_roundedClips.clear();
    ShaderProgram::setClips({});
    return false;
  }
  glFlush();
  return true;
}

bool GlesRenderBackend::endFrame(RenderTarget& target, std::span<const DamageRect> damage) {
  flushBatches();
  if (!m_clipMaskUsed) {
    m_clipMask.releaseImages();
  }
  if (m_clipMaskFailed) {
    // The previous presented buffer must survive a failed deep clip. The caller forgets the damaged back buffer
    // and retries a full repaint. Do not expose a partially updated offscreen texture either.
    if (auto* offscreen = glesOffscreenTarget(target); offscreen != nullptr) {
      offscreen->markFrameInvalid();
      GlesFramebuffer::bindDefault();
    }
    if (m_gpuTimer) m_gpuTimer->end();
    m_roundedClips.clear();
    ShaderProgram::setClips({});
    return false;
  }
  if (auto* offscreen = glesOffscreenTarget(target); offscreen != nullptr) {
    offscreen->markFrame();
    // A window surface's makeCurrent keeps the binding when its EGL surface is already current.
    GlesFramebuffer::bindDefault();
    return true;
  }
  if (m_gpuTimer) {
    m_gpuTimer->end();
  }
  auto& surface = glesSurfaceTarget(target);
  const auto swapStart = std::chrono::steady_clock::now();
  if (const double drawMs = std::chrono::duration<double, std::milli>(swapStart - g_frameBegin).count();
      drawMs > 2.0 && noctalia::profiling::enabled()) {
    kLog.info("frame draw {:.1f} ms ({}x{})", drawMs, target.bufferWidth(), target.bufferHeight());
  }
  std::vector<EGLint> rects;
  if (m_swapWithDamage != nullptr) {
    const auto height = static_cast<float>(target.bufferHeight());
    rects.reserve(damage.size() * 4);
    for (const DamageRect& r : damage) {
      // EGL damage rects have a bottom-left origin.
      rects.push_back(static_cast<EGLint>(std::floor(r.x0)));
      rects.push_back(static_cast<EGLint>(std::floor(height - r.y1)));
      rects.push_back(static_cast<EGLint>(std::ceil(r.x1) - std::floor(r.x0)));
      rects.push_back(static_cast<EGLint>(std::ceil(r.y1) - std::floor(r.y0)));
    }
  }
  EGLint swapWidth = 0;
  EGLint swapHeight = 0;
  eglQuerySurface(m_display, surface.eglSurface(), EGL_WIDTH, &swapWidth);
  eglQuerySurface(m_display, surface.eglSurface(), EGL_HEIGHT, &swapHeight);
  const EGLBoolean swapped = rects.empty()
      ? eglSwapBuffers(m_display, surface.eglSurface())
      : m_swapWithDamage(m_display, surface.eglSurface(), rects.data(), static_cast<EGLint>(rects.size() / 4));
  if (swapped == EGL_TRUE) {
    const bool compilerReleased = ShaderProgram::releaseCompiler();
    if (startup_metrics::recordFirstFrame() || compilerReleased) {
      // Startup temporaries (icon JSON, font setup, compiler state) are freed by now; hand their pages back.
      sys::releaseFreeHeap();
    }
  }
  if (swapped != EGL_TRUE) {
    // A failed swap is not fatal: during compositor teardown (session logout,
    // output removal) the wl_egl_window backing buffer can be invalidated and
    // eglSwapBuffers returns EGL_FALSE, sometimes with EGL_SUCCESS. Genuine GPU
    // context loss is detected separately via graphicsResetStatus(). Skip this
    // frame instead of killing the shell.
    kLog.warn("eglSwapBuffers failed ({}); skipping frame", eglErrorDetail(eglGetError()));
    return false;
  }
  if (std::cmp_not_equal(swapWidth, target.bufferWidth()) || std::cmp_not_equal(swapHeight, target.bufferHeight())) {
    target.markStaleSizeSwap();
  }
  const float ms = elapsedSince(swapStart);
  logSlowRenderOperation(
      ms, "eglSwapBuffers took {:.1F}ms ({}x{} logical, {}x{} buffer)", ms, target.logicalWidth(),
      target.logicalHeight(), target.bufferWidth(), target.bufferHeight()
  );
  return true;
}

RenderGraphicsResetStatus GlesRenderBackend::graphicsResetStatus() { return currentGlContextResetStatus(); }

void GlesRenderBackend::invalidateGpuResources() {
  flushBatches();
  if (m_display == EGL_NO_DISPLAY || m_context == EGL_NO_CONTEXT) {
    return;
  }
  if (eglGetCurrentContext() != m_context && !makeCurrentNoSurface()) {
    kLog.warn("skipping GPU resource invalidation: could not make context current");
    return;
  }

  destroyGpuObjects();
}

void GlesRenderBackend::abandonAfterGraphicsReset() noexcept {
  m_batches.clear();
  // Every object in the dead share group is already invalid, and by the time the second
  // backend gets here the first one has left no context current. Forget the GL names
  // instead of issuing deletes that would run with no context bound.
  m_textureManager.abandonGpuResources();
  abandonGpuObjects();

  if (m_display != EGL_NO_DISPLAY) {
    eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  }
  if (m_ownsContext && m_context != EGL_NO_CONTEXT && m_display != EGL_NO_DISPLAY) {
    eglDestroyContext(m_display, m_context);
  } else if (m_shared != nullptr) {
    m_shared->releaseRenderContext(m_context);
  }

  m_shared = nullptr;
  m_display = EGL_NO_DISPLAY;
  m_config = nullptr;
  m_context = EGL_NO_CONTEXT;
  m_ownsContext = false;
  m_maxTextureSize = 0;
}

std::unique_ptr<RenderSurfaceTarget> GlesRenderBackend::createSurfaceTarget(std::unique_ptr<NativeEglWindow> window) {
  return std::make_unique<GlesSurfaceTarget>(m_display, m_config, std::move(window));
}

std::unique_ptr<RenderSurfaceTarget> GlesRenderBackend::createOffscreenTarget() {
  return std::make_unique<GlesOffscreenTarget>(m_textureManager);
}

TextureId GlesRenderBackend::finishedOffscreenTexture(RenderTarget& target) {
  flushBatches();
  auto* offscreen = glesOffscreenTarget(target);
  if (offscreen == nullptr || !offscreen->hasFrame() || !makeCurrent(target)) {
    return {};
  }
  glFinish();
  GlesFramebuffer::bindDefault();
  return offscreen->colorTexture();
}

bool GlesRenderBackend::readPixels(RenderTarget& target, std::span<std::uint8_t> rgba) {
  flushBatches();
  auto* offscreen = glesOffscreenTarget(target);
  const std::size_t width = target.bufferWidth();
  const std::size_t height = target.bufferHeight();
  const std::size_t stride = width * 4;
  if (offscreen == nullptr || !offscreen->hasFrame() || rgba.size() < stride * height || !makeCurrent(target)) {
    return false;
  }
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height), GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
  // GL rows start at the bottom.
  std::vector<std::uint8_t> row(stride);
  for (std::size_t top = 0, bottom = height - 1; top < bottom; ++top, --bottom) {
    std::uint8_t* a = rgba.data() + top * stride;
    std::uint8_t* b = rgba.data() + bottom * stride;
    std::copy_n(a, stride, row.data());
    std::copy_n(b, stride, a);
    std::copy_n(row.data(), stride, b);
  }
  GlesFramebuffer::bindDefault();
  return true;
}

std::unique_ptr<RenderFramebuffer> GlesRenderBackend::createFramebuffer(std::uint32_t width, std::uint32_t height) {
  flushBatches();
  auto framebuffer = std::make_unique<GlesFramebuffer>();
  if (!framebuffer->create(m_textureManager, width, height)) {
    return nullptr;
  }
  return framebuffer;
}

void GlesRenderBackend::bindFramebuffer(const RenderFramebuffer& framebuffer) {
  flushBatches();
  const auto* glesFramebuffer = dynamic_cast<const GlesFramebuffer*>(&framebuffer);
  if (glesFramebuffer == nullptr || !glesFramebuffer->valid()) {
    throw std::runtime_error("GLES backend received an incompatible framebuffer");
  }
  glesFramebuffer->bind();
}

void GlesRenderBackend::bindDefaultFramebuffer() {
  flushBatches();
  GlesFramebuffer::bindDefault();
}

std::optional<RenderLayer> GlesRenderBackend::beginLayer(std::uint32_t width, std::uint32_t height) {
  flushBatches();
  if (m_layerReturn || width == 0 || height == 0) {
    return std::nullopt;
  }
  if (!m_layer || !m_layer->valid() || m_layer->width() < width || m_layer->height() < height) {
    const std::uint32_t w = std::max(width, m_layer ? m_layer->width() : 0U);
    const std::uint32_t h = std::max(height, m_layer ? m_layer->height() : 0U);
    GLint bound = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
    auto layer = std::make_unique<GlesFramebuffer>();
    const bool made = layer->create(m_textureManager, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(bound));
    if (!made) {
      m_layer.reset();
      return std::nullopt;
    }
    m_layer = std::move(layer);
  }
  LayerReturn back;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &back.framebuffer);
  back.viewportWidth = m_viewportWidth;
  back.viewportHeight = m_viewportHeight;
  back.scissor = m_scissor;
  m_layerReturn = std::move(back);
  setRoundedClips(0.0F, 0.0F, {});

  m_layer->bind();
  m_viewportValid = false;
  setViewport(width, height);
  disableScissor();
  applyScissor(m_scissor);
  glClearColor(0.0F, 0.0F, 0.0F, 0.0F);
  glClear(GL_COLOR_BUFFER_BIT);
  return RenderLayer{.texture = m_layer->colorTexture(), .textureWidth = m_layer->width(),
                     .textureHeight = m_layer->height()};
}

void GlesRenderBackend::endLayer() {
  flushBatches();
  if (!m_layerReturn) {
    return;
  }
  LayerReturn back = *std::exchange(m_layerReturn, std::nullopt);
  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(back.framebuffer));
  m_viewportValid = false;
  setViewport(back.viewportWidth, back.viewportHeight);
  m_scissor = back.scissor;
  setRoundedClips(0.0F, 0.0F, {});
}

void GlesRenderBackend::forgetLastTarget() {
  GlesFramebuffer pixel;
  if (!makeCurrentNoSurface() || !pixel.create(m_textureManager, 1, 1)) {
    return;
  }
  pixel.bind();
  glDisable(GL_SCISSOR_TEST);
  glClear(GL_COLOR_BUFFER_BIT);
  glFlush();
  GlesFramebuffer::bindDefault();
}

void GlesRenderBackend::renewContext(GlSharedContext& shared) {
  if (!shared.hasSharedContext() || m_layerReturn || !makeCurrentNoSurface()
      || !std::string_view(safeCString(reinterpret_cast<const char*>(glGetString(GL_RENDERER))))
              .starts_with("llvmpipe")) {
    return;
  }
  // What belongs to this context alone goes with it.
  m_clipMask.destroy();
  m_layer.reset();
  m_galaxyProgram.destroy();
  m_liveSceneProgram.destroy();
  m_sakuraProgram.destroy();
  m_turningGalaxyProgram.destroy();
  if (m_gpuTimer) {
    m_gpuTimer->destroy();
    m_gpuTimer.reset();
  }
  if (GlesFramebuffer::count() > 0) {
    return;
  }

  if (!m_ownsContext) {
    shared.renewRootContext(m_context);
    m_context = shared.rootContext();
    forgetContextState();
    return;
  }

  const EGLContext renewed = shared.createContext(m_context, "render");
  if (renewed == EGL_NO_CONTEXT || eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, renewed) != EGL_TRUE) {
    kLog.warn("the render context stays: no new one ({})", eglErrorDetail(eglGetError()));
    if (renewed != EGL_NO_CONTEXT) {
      eglDestroyContext(m_display, renewed);
    }
    return;
  }
  eglDestroyContext(m_display, std::exchange(m_context, renewed));
  shared.renewRootContext(m_context);
  forgetContextState();
}

void GlesRenderBackend::forgetContextState() {
  m_viewportValid = false;
  m_blendMode.reset();
  m_scissor.reset();
  glDisable(GL_SCISSOR_TEST);
  m_glScissor.reset();
}

void GlesRenderBackend::releaseUnusedLiveArt() {
  m_sakuraProgram.pruneExpired();
  m_turningGalaxyProgram.pruneExpired();
}

void GlesRenderBackend::releaseLayer() {
  if (!m_layerReturn) {
    m_layer.reset();
    if (m_clipMask.texture() != 0) {
      flushBatches();
      m_roundedClips.clear();
      ShaderProgram::setClips({});
    }
    m_clipMask.releaseImages();
    if (m_clipScratch.capacity() > ShaderProgram::kMaxClips) {
      std::vector<ShaderClip>{}.swap(m_clipScratch);
    }
  }
  m_batches.releaseMemory();
}

void GlesRenderBackend::setViewport(std::uint32_t width, std::uint32_t height) {
  flushBatches();
  if (m_viewportValid && m_viewportWidth == width && m_viewportHeight == height) {
    return;
  }
  glViewport(0, 0, static_cast<GLint>(width), static_cast<GLint>(height));
  m_viewportWidth = width;
  m_viewportHeight = height;
  m_viewportValid = true;
}

void GlesRenderBackend::erase(float surfaceWidth, float surfaceHeight) {
  const std::optional<DamageRect> area = cut(surfaceWidth, surfaceHeight);
  if (!area || !m_roundedClips.empty() || m_blendMode != RenderBlendMode::PremultipliedAlpha) {
    clear(rgba(0.0F, 0.0F, 0.0F, 0.0F));
    return;
  }
  static constexpr std::array<float, 12> kNoTexcoords{};
  const DamageRect& q = *area;
  const std::array<float, 12> positions{q.x0, q.y0, q.x1, q.y0, q.x0, q.y1, q.x0, q.y1, q.x1, q.y0, q.x1, q.y1};
  queueQuads(
      DrawBatches::Kind::Opaque, {}, surfaceWidth, surfaceHeight, positions, kNoTexcoords, 1.0F,
      rgba(0.0F, 0.0F, 0.0F, 0.0F)
  );
}

void GlesRenderBackend::clear(Color color) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kClear);
  glClearColor(color.r, color.g, color.b, color.a);
  glClear(GL_COLOR_BUFFER_BIT);
}

void GlesRenderBackend::setBlendMode(RenderBlendMode mode) {
  if (m_blendMode == mode) {
    return;
  }
  flushBatches();
  switch (mode) {
  case RenderBlendMode::Disabled:
    glDisable(GL_BLEND);
    break;
  case RenderBlendMode::StraightAlpha:
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    break;
  case RenderBlendMode::PremultipliedAlpha:
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    break;
  case RenderBlendMode::DestinationOut:
    glEnable(GL_BLEND);
    glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
    break;
  }
  m_blendMode = mode;
}

std::unique_ptr<RenderPictureRead> GlesRenderBackend::readPicture(
    const picture::Layout& layout, std::span<const picture::Source> sources, std::span<const TextureId> textures
) {
  if (!canReadPictures() || layout.width <= 0 || layout.height <= 0 || layout.width > maxTextureSize()
      || layout.height > maxTextureSize()) {
    return nullptr;
  }
  // The reader draws whole pictures, and sets the viewport and the blending on its own.
  applyScissor(std::nullopt);
  auto read = m_pictureReader.read(layout, sources, textures);
  m_viewportValid = false;
  m_blendMode.reset();
  return read;
}

bool GlesRenderBackend::canReadPictures() {
  // Pixel buffers and buffer mapping come with GLES 3.
  return makeCurrentNoSurface() && glesMajorVersion() >= 3;
}

void GlesRenderBackend::preparePictureRead() {
  if (canReadPictures()) {
    (void)m_pictureReader.prepare();
  }
}

int GlesRenderBackend::maxTextureSize() {
  if (m_maxTextureSize <= 0) {
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &m_maxTextureSize);
    if (m_maxTextureSize <= 0) {
      m_maxTextureSize = 2048;
    }
  }
  return m_maxTextureSize;
}

void GlesRenderBackend::drawFullscreenQuad(const ShaderProgram& program) {
  const GLint posAttr = glGetAttribLocation(program.id(), "a_position");
  if (posAttr < 0) {
    return;
  }

  static constexpr float kQuad[] = {
      0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 1.0F, 0.0F, 1.0F, 1.0F,
  };
  glVertexAttribPointer(static_cast<GLuint>(posAttr), 2, GL_FLOAT, GL_FALSE, 0, kQuad);
  glEnableVertexAttribArray(static_cast<GLuint>(posAttr));
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glDisableVertexAttribArray(static_cast<GLuint>(posAttr));
}

void GlesRenderBackend::setScissor(RenderScissor scissor) { m_scissor = scissor; }

void GlesRenderBackend::disableScissor() { m_scissor.reset(); }

void GlesRenderBackend::applyScissor(const std::optional<RenderScissor>& scissor) {
  if (scissor == m_glScissor) {
    return;
  }
  if (!scissor) {
    glDisable(GL_SCISSOR_TEST);
  } else {
    if (!m_glScissor) {
      glEnable(GL_SCISSOR_TEST);
    }
    glScissor(scissor->x, scissor->y, scissor->width, scissor->height);
  }
  m_glScissor = scissor;
}

void GlesRenderBackend::startDirectDraw() {
  flushBatches();
  applyScissor(m_scissor);
}

ClipSpace GlesRenderBackend::clipSpace(float surfaceWidth, float surfaceHeight) const {
  return {surfaceWidth, surfaceHeight, static_cast<float>(m_viewportWidth), static_cast<float>(m_viewportHeight)};
}

std::optional<DamageRect> GlesRenderBackend::cut(float surfaceWidth, float surfaceHeight) const {
  if (!m_scissor) {
    return std::nullopt;
  }
  const float sx = surfaceWidth / static_cast<float>(m_viewportWidth);
  const float sy = surfaceHeight / static_cast<float>(m_viewportHeight);
  const auto bottom = static_cast<float>(m_viewportHeight) - static_cast<float>(m_scissor->y); // GL rows start there
  return DamageRect{
      static_cast<float>(m_scissor->x) * sx, (bottom - static_cast<float>(m_scissor->height)) * sy,
      static_cast<float>(m_scissor->x + m_scissor->width) * sx, bottom * sy
  };
}

void GlesRenderBackend::setRoundedClips(
    float surfaceWidth, float surfaceHeight, std::span<const RenderRoundedClip> clips
) {
  if (clips.empty() && m_roundedClips.empty()) {
    return;
  }
  const bool deep = clips.size() > ShaderProgram::kMaxClips;
  std::array<ShaderClip, ShaderProgram::kMaxClips> shallow;
  std::span<ShaderClip> next;
  if (deep) {
    m_clipScratch.resize(clips.size());
    next = m_clipScratch;
  } else {
    next = std::span(shallow).first(clips.size());
  }
  for (std::size_t i = 0; i < clips.size(); ++i) {
    const RenderRoundedClip& clip = clips[i];
    const Mat3 local = clip.transform.inverse();
    const float sx = surfaceWidth / static_cast<float>(m_viewportWidth);
    const float sy = -surfaceHeight / static_cast<float>(m_viewportHeight); // GL rows start at the bottom
    const Vec2 origin = local.transformPoint(0.0F, surfaceHeight);
    next[i] = {
        .axes = {local.m[0] * sx, local.m[1] * sx, local.m[3] * sy, local.m[4] * sy},
        .box = {origin.x, origin.y, clip.width, clip.height},
        .radii = {clip.radii.tl, clip.radii.tr, clip.radii.br, clip.radii.bl},
    };
  }
  const std::span<const ShaderClip> wanted = next;
  ShaderClipTile tile;
  if (deep) {
    // Generate coverage only for the draw's scissor, aligned to the original target derivative quads.
    const auto w = static_cast<int>(m_viewportWidth);
    const auto h = static_cast<int>(m_viewportHeight);
    const auto bound = [](std::int64_t value, int limit) {
      return static_cast<int>(std::clamp<std::int64_t>(value, 0, limit));
    };
    const RenderScissor s = m_scissor.value_or(RenderScissor{0, 0, w, h});
    const int x = bound(s.x, w) & ~1;
    const int y = bound(s.y, h) & ~1;
    tile = {x, y, bound(static_cast<std::int64_t>(s.x) + s.width, w) - x,
                 bound(static_cast<std::int64_t>(s.y) + s.height, h) - y};
  }
  if (std::ranges::equal(wanted, m_roundedClips)
      && (!deep || (!m_clipMaskFailed && m_clipMask.texture() != 0 && m_clipMask.tile().contains(tile)))) {
    return;
  }
  flushBatches();
  m_roundedClips.assign(wanted.begin(), wanted.end());
  if (!deep) {
    ShaderProgram::setClips(m_roundedClips);
    return;
  }

  const bool es3 = glesMajorVersion() >= 3;
  if (!m_clipMaskFailed && m_clipMask.build(m_roundedClips, tile, es3)) {
    m_clipMaskUsed = true;
    m_deepClipsLogged = false;
    ShaderProgram::setClipMask(m_clipMask.texture(), m_clipMask.lowTexture(), m_clipMask.tile(), es3);
    return;
  }
  m_clipMaskFailed = true;
  ShaderProgram::failClips();
  if (!std::exchange(m_deepClipsLogged, true)) {
    kLog.error("{} nested rounded clips: {}; frame will be retried", clips.size(), m_clipMask.error());
  }
}

namespace {
  // Around the box from (x0, y0) to (x1, y1) placed by `transform`.
  DamageRect placed(const Mat3& transform, float x0, float y0, float x1, float y1) {
    const Vec2 a = transform.transformPoint(x0, y0);
    const Vec2 b = transform.transformPoint(x1, y0);
    const Vec2 c = transform.transformPoint(x0, y1);
    const Vec2 d = transform.transformPoint(x1, y1);
    return {
        std::min({a.x, b.x, c.x, d.x}), std::min({a.y, b.y, c.y, d.y}), std::max({a.x, b.x, c.x, d.x}),
        std::max({a.y, b.y, c.y, d.y})
    };
  }

  DamageRect intersection(const DamageRect& a, const DamageRect& b) {
    return {std::max(a.x0, b.x0), std::max(a.y0, b.y0), std::min(a.x1, b.x1), std::min(a.y1, b.y1)};
  }

  // Whether the sides of `r` lie between pixels, of which a unit holds sx by sy.
  bool wholePixels(const DamageRect& r, float sx, float sy) {
    const auto whole = [](float px) { return std::abs(px - std::round(px)) < 0.01F; };
    return whole(r.x0 * sx) && whole(r.y0 * sy) && whole(r.x1 * sx) && whole(r.y1 * sy);
  }

  // Whether a local unit is as many pixels across as down. The shaders smooth an edge over the mean of the two, so a
  // stretched shape has soft edges even where its sides lie between pixels.
  bool evenScale(const Mat3& transform, float sx, float sy) {
    const float x = transform.m[0] * sx;
    const float y = transform.m[4] * sy;
    return std::abs(x - y) <= 0.01F * std::max(x, y);
  }
} // namespace

void GlesRenderBackend::drawRect(
    float surfaceWidth, float surfaceHeight, float width, float height, const RoundedRectStyle& style,
    const Mat3& transform
) {
  if (RectProgram::batchable(style)) {
    if (RectProgram::paints(width, height, style)) {
      queueRect(surfaceWidth, surfaceHeight, width, height, style, transform);
    }
    return;
  }
  startDirectDraw();
  gpuMark(GpuSplitTimer::kRects);
  m_rectProgram.ensureInitialized();
  m_rectProgram.draw(surfaceWidth, surfaceHeight, width, height, style, transform);
}

void GlesRenderBackend::queueRect(
    float surfaceWidth, float surfaceHeight, float width, float height, const RoundedRectStyle& style,
    const Mat3& transform
) {
  const float pad = RectProgram::batchPadding(style);
  DrawBatches::Area area{.box = placed(transform, -pad, -pad, width + pad, height + pad), .hole = {}};
  const std::optional<DamageRect> edge = cut(surfaceWidth, surfaceHeight);
  if (edge && !edge->overlaps(area.box)) {
    return;
  }
  m_rectProgram.ensureBatchInitialized();
  const auto& m = transform.m;
  if (m[1] != 0.0F || m[3] != 0.0F || m[0] <= 0.0F || m[4] <= 0.0F) {
    const bool alone = edge && !edge->contains(area.box);
    if (alone) {
      flushBatches();
    }
    RectProgram::appendBatched(
        queue(DrawBatches::Kind::Rects, {}, area), clipSpace(surfaceWidth, surfaceHeight), width, height, style,
        transform
    );
    if (alone) {
      flushFirst(1, m_scissor);
    }
    return;
  }

  // The part that is nothing but the fill needs no rect shader. Its sides lie between pixels, so no pixel is drawn
  // twice or missed along them.
  const float sx = static_cast<float>(m_viewportWidth) / surfaceWidth;
  const float sy = static_cast<float>(m_viewportHeight) / surfaceHeight;
  const DamageRect box = placed(transform, 0.0F, 0.0F, width, height);
  const bool bare = RectProgram::isBare(style) && evenScale(transform, sx, sy) && wholePixels(box, sx, sy);
  std::optional<DamageRect> flat;
  if (bare) {
    flat = box;
  } else if (const std::optional<DamageRect> inner = RectProgram::interior(width, height, style)) {
    // The inset holds an edge smoothed over up to 2 units; a shape that is shrunk a lot smooths over more.
    const float more = std::max(0.0F, std::max(1.0F / (m[0] * sx), 1.0F / (m[4] * sy)) - 2.0F);
    const DamageRect fill{inner->x0 + more, inner->y0 + more, inner->x1 - more, inner->y1 - more};
    const DamageRect p = placed(transform, fill.x0, fill.y0, fill.x1, fill.y1);
    flat = DamageRect{
        std::ceil(p.x0 * sx) / sx, std::ceil(p.y0 * sy) / sy, std::floor(p.x1 * sx) / sx, std::floor(p.y1 * sy) / sy
    };
    if (fill.empty() || flat->empty()) {
      flat.reset(); // under a pixel, as while a card grows from nothing: its sides would change places
    }
  }
  if (flat && style.fill.a > 0.0F) {
    static constexpr std::array<float, 12> kNoTexcoords{};
    const DamageRect& q = *flat;
    const std::array<float, 12> positions{q.x0, q.y0, q.x1, q.y0, q.x0, q.y1, q.x0, q.y1, q.x1, q.y0, q.x1, q.y1};
    const bool opaque =
        style.fill.a >= 1.0F && m_roundedClips.empty() && m_blendMode == RenderBlendMode::PremultipliedAlpha;
    queueQuads(
        opaque ? DrawBatches::Kind::Opaque : DrawBatches::Kind::Color, {}, surfaceWidth, surfaceHeight, positions,
        kNoTexcoords, 1.0F, style.fill
    );
  }
  if (bare) {
    return;
  }

  const auto toLocal = [&](const DamageRect& r) {
    return DamageRect{(r.x0 - m[6]) / m[0], (r.y0 - m[7]) / m[4], (r.x1 - m[6]) / m[0], (r.y1 - m[7]) / m[4]};
  };
  std::optional<DamageRect> inside;
  std::optional<DamageRect> without;
  if (edge && !edge->contains(area.box)) {
    inside = toLocal(*edge);
    area.box = intersection(area.box, *edge);
  }
  if (flat) {
    without = toLocal(*flat);
    area.hole = *flat;
    if (area.hole.contains(area.box)) {
      return;
    }
  }
  RectProgram::appendBatched(
      queue(DrawBatches::Kind::Rects, {}, area), clipSpace(surfaceWidth, surfaceHeight), width, height, style,
      transform, without, inside
  );
}

bool GlesRenderBackend::isPlainCopy(const RenderImageDraw& draw, const DamageRect& area) const {
  const float sx = static_cast<float>(m_viewportWidth) / draw.surfaceWidth;
  const float sy = static_cast<float>(m_viewportHeight) / draw.surfaceHeight;
  const auto& m = draw.transform.m;
  const auto& uv = draw.uvRect;
  const auto& fade = draw.fade.stops;
  const auto inTexture = [](float v) { return v >= 0.0F && v <= 1.0F; };
  const bool fills = draw.fitMode == RenderImageFitMode::Stretch
      || std::abs(draw.textureWidth * draw.height - draw.textureHeight * draw.width) < 0.01F;
  return fills
      && !draw.monochromeTint
      && draw.radius <= 0.0F
      && (draw.borderWidth <= 0.0F || draw.borderColor.a <= 0.0F)
      && !draw.scrim.enabled
      && fade[1] <= fade[0]
      && fade[3] <= fade[2]
      && inTexture(uv[0])
      && inTexture(uv[1])
      && inTexture(uv[0] + uv[2])
      && inTexture(uv[1] + uv[3])
      && m[1] == 0.0F
      && m[3] == 0.0F
      && m[0] > 0.0F
      && m[4] > 0.0F
      && evenScale(draw.transform, sx, sy)
      && wholePixels(area, sx, sy);
}

void GlesRenderBackend::drawImage(const RenderImageDraw& draw) {
  if (draw.texture == 0 || draw.width <= 0.0F || draw.height <= 0.0F) {
    return;
  }
  const DamageRect area = placed(draw.transform, 0.0F, 0.0F, draw.width, draw.height);
  if (isPlainCopy(draw, area)) {
    queueQuad(
        draw.premultiplied ? DrawBatches::Kind::Premultiplied : DrawBatches::Kind::Straight, draw.texture,
        draw.surfaceWidth, draw.surfaceHeight, draw.width, draw.height, draw.uvRect, draw.opacity,
        draw.premultiplied ? rgba(1.0F, 1.0F, 1.0F, 1.0F) : draw.tint, draw.transform
    );
    return;
  }
  flushFirst(m_batches.countUnder(area));
  applyScissor(m_scissor);
  gpuMark(GpuSplitTimer::kImage);
  m_imageProgram.ensureInitialized();
  m_imageProgram.draw(
      draw.texture, draw.surfaceWidth, draw.surfaceHeight, draw.width, draw.height, draw.tint, draw.monochromeTint,
      draw.alphaMaskTint, draw.opacity, draw.radius, draw.borderColor, draw.borderWidth, static_cast<int>(draw.fitMode),
      draw.textureWidth, draw.textureHeight, draw.transform, draw.scrim, draw.uvRect, draw.premultiplied, draw.fade
  );
}

void GlesRenderBackend::drawGlyph(const RenderGlyphDraw& draw) {
  if (draw.texture == 0 || draw.width <= 0.0F || draw.height <= 0.0F) {
    return;
  }
  queueQuad(
      draw.tinted ? DrawBatches::Kind::Coverage : DrawBatches::Kind::Premultiplied, draw.texture, draw.surfaceWidth,
      draw.surfaceHeight, draw.width, draw.height, {draw.u0, draw.v0, draw.u1 - draw.u0, draw.v1 - draw.v0},
      draw.opacity, draw.tinted ? draw.tint : rgba(1.0F, 1.0F, 1.0F, 1.0F), draw.transform
  );
}

void GlesRenderBackend::drawGlyphRun(const RenderGlyphRun& run) {
  if (run.texture == 0) {
    return;
  }
  queueQuads(
      run.color ? DrawBatches::Kind::Premultiplied : DrawBatches::Kind::Coverage, run.texture, run.surfaceWidth,
      run.surfaceHeight, run.positions, run.texcoords, run.opacity, run.tint
  );
}

void GlesRenderBackend::queueQuad(
    DrawBatches::Kind kind, TextureId texture, float surfaceWidth, float surfaceHeight, float width, float height,
    const std::array<float, 4>& uvRect, float opacity, const Color& tint, const Mat3& transform
) {
  static constexpr std::array<float, 12> kCorners{0, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 1};
  std::array<float, 12> positions;
  std::array<float, 12> texcoords;
  for (std::size_t i = 0; i < kCorners.size(); i += 2) {
    const Vec2 p = transform.transformPoint(kCorners[i] * width, kCorners[i + 1] * height);
    positions[i] = p.x;
    positions[i + 1] = p.y;
    texcoords[i] = uvRect[0] + kCorners[i] * uvRect[2];
    texcoords[i + 1] = uvRect[1] + kCorners[i + 1] * uvRect[3];
  }
  queueQuads(kind, texture, surfaceWidth, surfaceHeight, positions, texcoords, opacity, tint);
}

void GlesRenderBackend::queueQuads(
    DrawBatches::Kind kind, TextureId texture, float surfaceWidth, float surfaceHeight,
    std::span<const float> positions, std::span<const float> texcoords, float opacity, const Color& tint
) {
  constexpr std::size_t kQuad = 12;
  if (positions.size() < kQuad || texcoords.size() < positions.size()) {
    return;
  }
  DamageRect area{positions[0], positions[1], positions[0], positions[1]};
  for (std::size_t i = 2; i + 1 < positions.size(); i += 2) {
    area.x0 = std::min(area.x0, positions[i]);
    area.x1 = std::max(area.x1, positions[i]);
    area.y0 = std::min(area.y0, positions[i + 1]);
    area.y1 = std::max(area.y1, positions[i + 1]);
  }
  const std::optional<DamageRect> edge = cut(surfaceWidth, surfaceHeight);
  if (edge && !edge->overlaps(area)) {
    return;
  }
  if (edge && !edge->contains(area)) {
    // Upright quads hold their corners as x0 y0, x1 y0, x0 y1, x0 y1, x1 y0, x1 y1.
    if (positions[1] != positions[3]
        || positions[0] != positions[4]
        || positions[2] <= positions[0]
        || positions[5] <= positions[1]) {
      flushBatches();
      QuadProgram::append(
          queue(kind, texture, {.box = area, .hole = {}}), clipSpace(surfaceWidth, surfaceHeight), positions, texcoords,
          opacity, tint
      );
      flushFirst(1, m_scissor);
      return;
    }
    m_cutPositions.clear();
    m_cutTexcoords.clear();
    for (std::size_t i = 0; i + kQuad <= positions.size(); i += kQuad) {
      const DamageRect box{positions[i], positions[i + 1], positions[i + 10], positions[i + 11]};
      const DamageRect kept = intersection(box, *edge);
      if (kept.empty()) {
        continue;
      }
      const DamageRect uv{texcoords[i], texcoords[i + 1], texcoords[i + 10], texcoords[i + 11]};
      const float du = (uv.x1 - uv.x0) / (box.x1 - box.x0);
      const float dv = (uv.y1 - uv.y0) / (box.y1 - box.y0);
      const DamageRect keptUv{
          uv.x0 + (kept.x0 - box.x0) * du, uv.y0 + (kept.y0 - box.y0) * dv, uv.x1 - (box.x1 - kept.x1) * du,
          uv.y1 - (box.y1 - kept.y1) * dv
      };
      const auto append = [](std::vector<float>& out, const DamageRect& q) {
        out.insert(out.end(), {q.x0, q.y0, q.x1, q.y0, q.x0, q.y1, q.x0, q.y1, q.x1, q.y0, q.x1, q.y1});
      };
      append(m_cutPositions, kept);
      append(m_cutTexcoords, keptUv);
    }
    if (m_cutPositions.empty()) {
      return;
    }
    area = intersection(area, *edge);
    positions = m_cutPositions;
    texcoords = m_cutTexcoords;
  }
  QuadProgram::append(
      queue(kind, texture, {.box = area, .hole = {}}), clipSpace(surfaceWidth, surfaceHeight), positions, texcoords,
      opacity, tint
  );
}

std::vector<float>& GlesRenderBackend::queue(DrawBatches::Kind kind, TextureId texture, const DrawBatches::Area& area) {
  if (m_batches.full()) {
    flushBatches();
  }
  ++m_batchStats.items;
  return m_batches.add(kind, texture, area);
}

void GlesRenderBackend::flushFirst(std::size_t count, const std::optional<RenderScissor>& scissor) {
  if (count == 0) {
    return;
  }
  applyScissor(scissor);
  count = m_batches.cutHidden(count);
  using Kind = DrawBatches::Kind;
  using Source = QuadProgram::Source;
  for (const DrawBatches::Batch& batch : m_batches.batches().first(count)) {
    ++m_batchStats.draws;
    for (const DrawBatches::Area& area : batch.areas) {
      m_batchStats.painted += area.box.area() - area.hole.area();
    }
    switch (batch.kind) {
    case Kind::Rects:
      gpuMark(GpuSplitTimer::kRects);
      m_rectProgram.drawBatched(batch.vertices);
      break;
    case Kind::Coverage:
      gpuMark(GpuSplitTimer::kGlyph);
      m_quadProgram.draw(batch.texture, batch.vertices, Source::Coverage);
      break;
    case Kind::Premultiplied:
      gpuMark(GpuSplitTimer::kGlyph);
      m_quadProgram.draw(batch.texture, batch.vertices, Source::Premultiplied);
      break;
    case Kind::Straight:
      gpuMark(GpuSplitTimer::kImage);
      m_quadProgram.draw(batch.texture, batch.vertices, Source::Straight);
      break;
    case Kind::Color:
      gpuMark(GpuSplitTimer::kFills);
      m_quadProgram.draw({}, batch.vertices, Source::Color);
      break;
    case Kind::Opaque:
      gpuMark(GpuSplitTimer::kFills);
      glDisable(GL_BLEND);
      m_quadProgram.draw({}, batch.vertices, Source::Color);
      glEnable(GL_BLEND);
      break;
    }
  }
  m_batches.drop(count);
}

void GlesRenderBackend::flushBatches() { flushFirst(m_batches.batches().size()); }

void GlesRenderBackend::drawSpinner(
    float surfaceWidth, float surfaceHeight, float width, float height, const SpinnerStyle& style, const Mat3& transform
) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kSpinner);
  m_spinnerProgram.ensureInitialized();
  m_spinnerProgram.draw(surfaceWidth, surfaceHeight, width, height, style, transform);
}

void GlesRenderBackend::drawCountdownRing(
    float surfaceWidth, float surfaceHeight, float width, float height, const CountdownRingStyle& style,
    const Mat3& transform
) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  m_countdownRingProgram.ensureInitialized();
  m_countdownRingProgram.draw(surfaceWidth, surfaceHeight, width, height, style, transform);
}

void GlesRenderBackend::drawFingerprint(
    float surfaceWidth, float surfaceHeight, float width, float height, const FingerprintStyle& style,
    const Mat3& transform
) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  m_fingerprintProgram.ensureInitialized();
  m_fingerprintProgram.draw(surfaceWidth, surfaceHeight, width, height, style, transform);
}

void GlesRenderBackend::drawScreenCorner(
    float surfaceWidth, float surfaceHeight, float width, float height, const ScreenCornerStyle& style,
    const Mat3& transform
) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  m_screenCornerProgram.ensureInitialized();
  m_screenCornerProgram.draw(surfaceWidth, surfaceHeight, width, height, style, transform);
}

void GlesRenderBackend::drawAudioSpectrum(
    float surfaceWidth, float surfaceHeight, float pixelScaleX, float pixelScaleY, float width, float height,
    const AudioSpectrumStyle& style, std::span<const float> values, const Mat3& transform
) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  m_audioSpectrumProgram.ensureInitialized();
  m_audioSpectrumProgram.draw(
      surfaceWidth, surfaceHeight, pixelScaleX, pixelScaleY, width, height, style, values, transform
  );
}

void GlesRenderBackend::drawFancyAudioVisualizer(
    TextureId audioTexture, int textureWidth, float surfaceWidth, float surfaceHeight, float width, float height,
    const FancyAudioVisualizerStyle& style, const Mat3& transform
) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  (void)textureWidth;
  m_fancyAudioVisualizerProgram.ensureInitialized();
  m_fancyAudioVisualizerProgram.draw(audioTexture, surfaceWidth, surfaceHeight, width, height, style, transform);
}

void GlesRenderBackend::drawEffect(
    float surfaceWidth, float surfaceHeight, float width, float height, const EffectStyle& style, const Mat3& transform
) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kEffect);
  m_effectProgram.ensureInitialized();
  m_effectProgram.draw(surfaceWidth, surfaceHeight, width, height, style, transform);
}

void GlesRenderBackend::drawGraph(
    TextureId dataTexture, int textureWidth, float surfaceWidth, float surfaceHeight, float width, float height,
    const GraphStyle& style, const Mat3& transform
) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  m_graphProgram.ensureInitialized();
  m_graphProgram.draw(dataTexture, textureWidth, surfaceWidth, surfaceHeight, width, height, style, transform);
}

void GlesRenderBackend::drawShaderScene(const ShaderSceneDraw& scene) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kScene);
  m_shaderSceneProgram.draw(scene);
}

void GlesRenderBackend::drawTerminalGrid(const TerminalGridDraw& grid) {
  startDirectDraw();
  m_terminalGridProgram.ensureInitialized();
  gpuMark(GpuSplitTimer::gridKind(grid.phases));
  m_terminalGridProgram.draw(grid);
}

void GlesRenderBackend::drawWallpaper(const WallpaperDrawParams& params) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  m_wallpaperProgram.ensureInitialized(params.transition);
  // A source may be see-through (a fade to a transparent colour); the output is premultiplied.
  setBlendMode(RenderBlendMode::PremultipliedAlpha);
  m_wallpaperProgram.draw(params);
}

void GlesRenderBackend::drawWallpaperMask(const WallpaperMaskDrawParams& params) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  m_wallpaperMaskProgram.ensureInitialized();
  m_wallpaperMaskProgram.draw(params);
}

void GlesRenderBackend::drawTextureShader(const TextureShaderDraw& draw) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  m_textureShaderProgram.draw(draw);
}

void GlesRenderBackend::drawGalaxy(const GalaxyDraw& draw) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  if (!m_galaxyProgram.hasFormats()) {
    m_galaxyProgram.setFormats({
        .es3 = glesMajorVersion() >= 3,
        .colorBufferHalfFloat = hasGlExtension("GL_EXT_color_buffer_half_float"),
        .colorBufferFloat = hasGlExtension("GL_EXT_color_buffer_float"),
        .textureHalfFloat = hasGlExtension("GL_OES_texture_half_float"),
        .textureHalfFloatLinear = hasGlExtension("GL_OES_texture_half_float_linear"),
    });
  }
  setBlendMode(RenderBlendMode::PremultipliedAlpha);
  m_galaxyProgram.draw(draw);
}

void GlesRenderBackend::drawLiveScene(const LiveSceneDraw& draw) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  setBlendMode(RenderBlendMode::PremultipliedAlpha);
  m_liveSceneProgram.draw(draw);
}

void GlesRenderBackend::drawLiveArt(const LiveArtDraw& draw) {
  if (draw.art == nullptr) {
    return;
  }
  startDirectDraw();
  gpuMark(GpuSplitTimer::kOtherDraw);
  setBlendMode(RenderBlendMode::PremultipliedAlpha);
  switch (draw.art->kind()) {
  case live::Art::Kind::Sakura: m_sakuraProgram.draw(draw); break;
  case live::Art::Kind::Galaxy: m_turningGalaxyProgram.draw(draw); break;
  }
}

void GlesRenderBackend::drawFullscreenTexture(TextureId texture, bool flipY) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kFullscreen);
  if (texture == 0) {
    return;
  }

  ensureFullscreenTextureProgram();
  m_fullscreenTextureProgram.use();
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture.value()));

  const GLint textureLoc = glGetUniformLocation(m_fullscreenTextureProgram.id(), "u_texture");
  const GLint flipLoc = glGetUniformLocation(m_fullscreenTextureProgram.id(), "u_flipY");
  glUniform1i(textureLoc, 0);
  glUniform1f(flipLoc, flipY ? 1.0F : 0.0F);
  drawFullscreenQuad(m_fullscreenTextureProgram);
}

void GlesRenderBackend::drawFullscreenTint(Color color) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kFullscreen);
  ensureFullscreenTintProgram();
  m_fullscreenTintProgram.use();
  const GLint colorLoc = glGetUniformLocation(m_fullscreenTintProgram.id(), "u_color");
  glUniform4f(colorLoc, color.r, color.g, color.b, color.a);
  drawFullscreenQuad(m_fullscreenTintProgram);
}

void GlesRenderBackend::drawFramebufferBlur(
    TextureId sourceTexture, std::uint32_t width, std::uint32_t height, float directionX, float directionY, float radius
) {
  startDirectDraw();
  gpuMark(GpuSplitTimer::kBlur);
  if (sourceTexture == 0) {
    return;
  }

  m_blurProgram.ensureInitialized();
  m_blurProgram.draw(sourceTexture, width, height, directionX, directionY, radius);
}

void GlesRenderBackend::ensureFullscreenTextureProgram() {
  if (!m_fullscreenTextureProgram.isValid()) {
    m_fullscreenTextureProgram.create(kFullscreenVertexShader, kFullscreenTextureFragmentShader);
  }
}

void GlesRenderBackend::ensureFullscreenTintProgram() {
  if (!m_fullscreenTintProgram.isValid()) {
    m_fullscreenTintProgram.create(kFullscreenVertexShader, kFullscreenTintFragmentShader);
  }
}

void GlesRenderBackend::destroyGpuObjects() {
  m_batches.clear();
  m_clipMask.destroy();
  m_roundedClips.clear();
  ShaderProgram::setClips({});
  m_layerReturn.reset();
  m_layer.reset();
  if (m_gpuTimer) {
    m_gpuTimer->destroy();
    m_gpuTimer.reset();
  }
  m_rectProgram.destroy();
  m_imageProgram.destroy();
  m_quadProgram.destroy();
  m_spinnerProgram.destroy();
  m_countdownRingProgram.destroy();
  m_fingerprintProgram.destroy();
  m_screenCornerProgram.destroy();
  m_audioSpectrumProgram.destroy();
  m_fancyAudioVisualizerProgram.destroy();
  m_effectProgram.destroy();
  m_graphProgram.destroy();
  m_terminalGridProgram.destroy();
  m_shaderSceneProgram.destroy();
  m_wallpaperProgram.destroy();
  m_wallpaperMaskProgram.destroy();
  m_textureShaderProgram.destroy();
  m_galaxyProgram.destroy();
  m_liveSceneProgram.destroy();
  m_sakuraProgram.destroy();
  m_turningGalaxyProgram.destroy();
  m_blurProgram.destroy();
  m_fullscreenTextureProgram.destroy();
  m_fullscreenTintProgram.destroy();
  m_pictureReader.destroy();
  m_textureManager.cleanup();
}

void GlesRenderBackend::abandonGpuObjects() noexcept {
  m_batches.clear();
  m_clipMask.abandon();
  m_roundedClips.clear();
  ShaderProgram::setClips({});
  m_layerReturn.reset();
  if (m_layer) {
    m_layer->abandon();
    m_layer.reset();
  }
  m_gpuTimer.reset();
  m_rectProgram.abandon();
  m_imageProgram.abandon();
  m_quadProgram.abandon();
  m_spinnerProgram.abandon();
  m_countdownRingProgram.abandon();
  m_fingerprintProgram.abandon();
  m_screenCornerProgram.abandon();
  m_audioSpectrumProgram.abandon();
  m_fancyAudioVisualizerProgram.abandon();
  m_effectProgram.abandon();
  m_graphProgram.abandon();
  m_terminalGridProgram.abandon();
  m_shaderSceneProgram.abandon();
  m_wallpaperProgram.abandon();
  m_wallpaperMaskProgram.abandon();
  m_textureShaderProgram.abandon();
  m_galaxyProgram.abandon();
  m_liveSceneProgram.abandon();
  m_sakuraProgram.abandon();
  m_turningGalaxyProgram.abandon();
  m_blurProgram.abandon();
  m_fullscreenTextureProgram.abandon();
  m_fullscreenTintProgram.abandon();
  m_pictureReader.abandon();
}

void GlesRenderBackend::cleanup() {
  m_batches.clear();
  if (m_display != EGL_NO_DISPLAY && m_context != EGL_NO_CONTEXT) {
    eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_context);
  }

  destroyGpuObjects();

  if (m_display != EGL_NO_DISPLAY) {
    eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  }

  if (m_ownsContext && m_context != EGL_NO_CONTEXT && m_display != EGL_NO_DISPLAY) {
    eglDestroyContext(m_display, m_context);
  } else if (m_shared != nullptr) {
    m_shared->releaseRenderContext(m_context);
  }

  m_shared = nullptr;
  m_display = EGL_NO_DISPLAY;
  m_config = nullptr;
  m_context = EGL_NO_CONTEXT;
  m_ownsContext = false;
  m_maxTextureSize = 0;
}
