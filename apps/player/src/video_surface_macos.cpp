#include "video_surface_macos.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "mpv_lib.h"
#include "mpv_player.h"
#include "platform/surface.h"
#include "render/backend/native_egl_window.h"
#include "render/gl_shared_context.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>

namespace {
  constexpr Logger kLog("mac-video");

  void* procAddress(void*, const char* name) { return reinterpret_cast<void*>(eglGetProcAddress(name)); }

  class ContextScope {
  public:
    explicit ContextScope(EGLDisplay display)
        : m_display(display), m_context(eglGetCurrentContext()), m_draw(eglGetCurrentSurface(EGL_DRAW)),
          m_read(eglGetCurrentSurface(EGL_READ)) {}
    ~ContextScope() { eglMakeCurrent(m_display, m_draw, m_read, m_context); }
    ContextScope(const ContextScope&) = delete;
    ContextScope& operator=(const ContextScope&) = delete;

  private:
    EGLDisplay m_display;
    EGLContext m_context;
    EGLSurface m_draw, m_read;
  };
} // namespace

struct VideoSurface::FrameWake : std::enable_shared_from_this<FrameWake> {
  VideoSurface* owner = nullptr; // Read and cleared on the UI thread only.
  std::atomic_bool pending{false};
};

VideoSurface::VideoSurface(GlSharedContext& gl, MpvPlayer& player)
    : m_gl(gl), m_player(player), m_wake(std::make_shared<FrameWake>()) {
  m_wake->owner = this;
}

VideoSurface::~VideoSurface() {
  m_wake->owner = nullptr;
  const EGLDisplay display = m_gl.display();
  if (m_render != nullptr) {
    const ContextScope restore(display);
    m_player.lib()->renderSetUpdateCallback(m_render, nullptr, nullptr);
    // The window drawable may already have disappeared, but the private context outlives it.
    if (eglMakeCurrent(display, m_cleanupSurface, m_cleanupSurface, m_context) != EGL_TRUE
        && eglMakeCurrent(display, m_surface, m_surface, m_context) != EGL_TRUE
        && eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_context) != EGL_TRUE) {
      kLog.error("macOS video EGL context lost during teardown");
      // libmpv requires its original context for renderFree, before the player itself can be destroyed.
      // If EGL cannot ever bind it, fail this standalone process rather than deleting in the UI context.
      std::_Exit(EXIT_FAILURE);
    }
    m_player.lib()->renderFree(m_render);
  }
  if (m_surface != EGL_NO_SURFACE) {
    eglDestroySurface(display, m_surface);
  }
  if (m_cleanupSurface != EGL_NO_SURFACE) {
    eglDestroySurface(display, m_cleanupSurface);
  }
  if (m_context != EGL_NO_CONTEXT) {
    eglDestroyContext(display, m_context);
  }
}

bool VideoSurface::attach(Surface& parent) {
  auto plane = parent.createVideoPlane();
  if (!plane) {
    return false;
  }
  const EGLDisplay display = m_gl.display();
  const auto window = reinterpret_cast<EGLNativeWindowType>(plane->resize(1, 1));
  const EGLSurface next = eglCreateWindowSurface(display, m_config, window, nullptr);
  if (next == EGL_NO_SURFACE) {
    kLog.warn("could not create the macOS video drawable (0x{:04x})", eglGetError());
    return false;
  }
  if (m_context != EGL_NO_CONTEXT) {
    bool ready = false;
    {
      const ContextScope restore(display);
      ready = eglMakeCurrent(display, next, next, m_context) == EGL_TRUE && eglSwapInterval(display, 0) == EGL_TRUE;
    }
    if (!ready) {
      kLog.warn("could not prepare the replacement macOS video drawable");
      eglDestroySurface(display, next);
      return false;
    }
  }
  plane->setFrameCallback([weak = std::weak_ptr<FrameWake>(m_wake)](bool exposed) {
    if (auto wake = weak.lock(); wake && wake->owner != nullptr) {
      wake->pending.store(false, std::memory_order_relaxed);
      if (exposed) {
        // libmpv may have consumed its frame-ready bit while no drawable was available.
        wake->owner->m_redraw.invalidate();
      }
      wake->owner->render();
    }
  });
  if (m_surface != EGL_NO_SURFACE) {
    eglDestroySurface(display, m_surface);
  }
  m_surface = next;
  m_plane = std::move(plane);
  m_parent = &parent;
  m_width = m_height = 0;
  return true;
}

bool VideoSurface::initialize(Surface& parent) {
  if (!m_player.ready()) {
    return false;
  }
  const EGLDisplay display = m_gl.display();
  const ContextScope restore(display);
  const EGLint format[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE,
                           EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
  EGLint configCount = 0;
  if (eglChooseConfig(display, format, &m_config, 1, &configCount) != EGL_TRUE || configCount == 0) {
    kLog.warn("no compatible macOS video EGL config");
    return false;
  }
  const EGLint cleanupSize[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
  m_cleanupSurface = eglCreatePbufferSurface(display, m_config, cleanupSize);
  if (m_cleanupSurface == EGL_NO_SURFACE || !attach(parent) || eglBindAPI(EGL_OPENGL_ES_API) != EGL_TRUE) {
    return false;
  }
  const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  m_context = eglCreateContext(display, m_config, EGL_NO_CONTEXT, attributes);
  if (m_context == EGL_NO_CONTEXT || eglMakeCurrent(display, m_surface, m_surface, m_context) != EGL_TRUE) {
    kLog.warn("could not bind the macOS video EGL context (0x{:04x})", eglGetError());
    return false;
  }

  if (eglSwapInterval(display, 0) != EGL_TRUE) {
    kLog.warn("could not set macOS video swap interval");
    return false;
  }

  mpv_opengl_init_params gl{.get_proc_address = procAddress, .get_proc_address_ctx = nullptr};
  mpv_render_param params[] = {
      {MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_OPENGL)},
      {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl},
      {MPV_RENDER_PARAM_INVALID, nullptr},
  };
  if (const int result = m_player.lib()->renderCreate(&m_render, m_player.handle(), params); result < 0) {
    m_render = nullptr;
    kLog.warn("mpv macOS render context: {}", m_player.lib()->errorString(result));
    return false;
  }
  m_player.lib()->renderSetUpdateCallback(m_render, onUpdate, m_wake.get());
  return true;
}

bool VideoSurface::reparent(Surface& parent) { return m_render != nullptr && (m_parent == &parent || attach(parent)); }

void VideoSurface::setGeometry(std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height, float scale) {
  if (m_plane == nullptr) {
    return;
  }
  scale = std::max(1.0F, scale);
  m_plane->place(x, y, width, height, scale);
  const int pixelsW = width > 0 ? std::max(1, static_cast<int>(std::lround(width * static_cast<double>(scale)))) : 0;
  const int pixelsH = height > 0 ? std::max(1, static_cast<int>(std::lround(height * static_cast<double>(scale)))) : 0;
  if (pixelsW == m_width && pixelsH == m_height) {
    return;
  }
  m_width = pixelsW;
  m_height = pixelsH;
  m_player.setViewSize(m_width, m_height);
  if (m_width > 0 && m_height > 0) {
    (void)m_plane->resize(static_cast<std::uint32_t>(m_width), static_cast<std::uint32_t>(m_height));
    m_redraw.invalidate();
    m_plane->requestFrame();
  }
}

void VideoSurface::onUpdate(void* context) {
  auto& wake = *static_cast<FrameWake*>(context);
  if (wake.pending.exchange(true, std::memory_order_relaxed)) {
    return;
  }
  DeferredCall::callLater([weak = wake.weak_from_this()] {
    if (auto live = weak.lock()) {
      if (live->owner != nullptr && live->owner->m_plane != nullptr) {
        live->owner->m_plane->requestFrame();
      } else {
        live->pending.store(false, std::memory_order_relaxed);
      }
    }
  });
}

void VideoSurface::retryDraw() {
  if (m_redraw.failed()) {
    m_plane->requestFrame();
  }
}

void VideoSurface::render() {
  if (m_render == nullptr || m_width <= 0 || m_height <= 0) {
    return;
  }
  const EGLDisplay display = m_gl.display();
  const ContextScope restore(display);
  if (eglMakeCurrent(display, m_surface, m_surface, m_context) != EGL_TRUE) {
    retryDraw();
    return;
  }
  const MpvLib& lib = *m_player.lib();
  const bool newFrame = (lib.renderUpdate(m_render) & MPV_RENDER_UPDATE_FRAME) != 0;
  if (!m_redraw.needed(newFrame)) {
    return;
  }
  mpv_opengl_fbo fbo{.fbo = 0, .w = m_width, .h = m_height, .internal_format = 0};
  int flip = 1;
  int block = 0;
  mpv_render_param params[] = {
      {MPV_RENDER_PARAM_OPENGL_FBO, &fbo},
      {MPV_RENDER_PARAM_FLIP_Y, &flip},
      {MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &block},
      {MPV_RENDER_PARAM_INVALID, nullptr},
  };
  if (lib.render(m_render, params) < 0 || eglSwapBuffers(display, m_surface) != EGL_TRUE) {
    retryDraw();
    return;
  }
  m_redraw.presented();
  lib.renderReportSwap(m_render);
  if (newFrame && !m_reportedFirstFrame) {
    m_reportedFirstFrame = true;
    kLog.debug("first macOS video frame {}x{}", fbo.w, fbo.h);
  }
}
