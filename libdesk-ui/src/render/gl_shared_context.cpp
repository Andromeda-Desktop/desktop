#include "render/gl_shared_context.h"

#include "core/log.h"
#include "core/sys/sys.h"
#include "platform/display.h"
#include "render/backend/render_backend.h"
#include "render/core/shader_program.h"
#include "render/core/startup_metrics.h"

#include <EGL/eglext.h>
#ifdef __APPLE__
#include <EGL/eglext_angle.h>
#endif
#include <GLES2/gl2.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <dlfcn.h>
#include <format>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <string_view>
#include <type_traits>
#include <vector>

#ifndef EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT
#define EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT 0x3138
#endif
#ifndef EGL_LOSE_CONTEXT_ON_RESET_EXT
#define EGL_LOSE_CONTEXT_ON_RESET_EXT 0x31BF
#endif
#ifndef EGL_GENERATE_RESET_ON_VIDEO_MEMORY_PURGE_NV
#define EGL_GENERATE_RESET_ON_VIDEO_MEMORY_PURGE_NV 0x334C
#endif
#ifndef GL_GUILTY_CONTEXT_RESET
#define GL_GUILTY_CONTEXT_RESET 0x8253
#endif
#ifndef GL_INNOCENT_CONTEXT_RESET
#define GL_INNOCENT_CONTEXT_RESET 0x8254
#endif
#ifndef GL_UNKNOWN_CONTEXT_RESET
#define GL_UNKNOWN_CONTEXT_RESET 0x8255
#endif
#ifndef GL_PURGED_CONTEXT_RESET_NV
#define GL_PURGED_CONTEXT_RESET_NV 0x92BB
#endif

namespace {

  constexpr Logger kLog("gl");

  // EGL_SURFACE_TYPE is index 1: initializeSurfaceless clears it, the surfaceless platform has no window configs.
  constexpr EGLint kConfigAttributes[] = {
      EGL_SURFACE_TYPE,
      EGL_WINDOW_BIT,
      EGL_RENDERABLE_TYPE,
      EGL_OPENGL_ES2_BIT,
      EGL_RED_SIZE,
      8,
      EGL_GREEN_SIZE,
      8,
      EGL_BLUE_SIZE,
      8,
      EGL_ALPHA_SIZE,
      8,
      EGL_STENCIL_SIZE, // rounded child clips (pushRoundedClip)
      8,
      EGL_NONE,
  };

  constexpr EGLint kPlainContextAttributes[] = {
      EGL_CONTEXT_CLIENT_VERSION,
      2,
      EGL_NONE,
  };

  using GraphicsResetStatusProc = GLenum(GL_APIENTRY*)();

  GraphicsResetStatusProc resolveGraphicsResetStatusProc() {
    for (const char* name :
         {"glGetGraphicsResetStatus", "glGetGraphicsResetStatusKHR", "glGetGraphicsResetStatusEXT"}) {
      if (auto* proc = reinterpret_cast<GraphicsResetStatusProc>(eglGetProcAddress(name)); proc != nullptr) {
        return proc;
      }
    }
    return nullptr;
  }

  std::string_view graphicsResetStatusName(RenderGraphicsResetStatus status) {
    switch (status) {
    case RenderGraphicsResetStatus::NoError:
      return "no-error";
    case RenderGraphicsResetStatus::Guilty:
      return "guilty-context-reset";
    case RenderGraphicsResetStatus::Innocent:
      return "innocent-context-reset";
    case RenderGraphicsResetStatus::Unknown:
      return "unknown-context-reset";
    case RenderGraphicsResetStatus::Purged:
      return "purged-context-reset";
    case RenderGraphicsResetStatus::Other:
      return "other-context-reset";
    }
    return "other-context-reset";
  }

  std::string_view eglErrorName(EGLint error) {
    switch (error) {
    case EGL_SUCCESS:
      return "EGL_SUCCESS";
    case EGL_NOT_INITIALIZED:
      return "EGL_NOT_INITIALIZED";
    case EGL_BAD_ACCESS:
      return "EGL_BAD_ACCESS";
    case EGL_BAD_ALLOC:
      return "EGL_BAD_ALLOC";
    case EGL_BAD_ATTRIBUTE:
      return "EGL_BAD_ATTRIBUTE";
    case EGL_BAD_CONTEXT:
      return "EGL_BAD_CONTEXT";
    case EGL_BAD_CONFIG:
      return "EGL_BAD_CONFIG";
    case EGL_BAD_CURRENT_SURFACE:
      return "EGL_BAD_CURRENT_SURFACE";
    case EGL_BAD_DISPLAY:
      return "EGL_BAD_DISPLAY";
    case EGL_BAD_SURFACE:
      return "EGL_BAD_SURFACE";
    case EGL_BAD_MATCH:
      return "EGL_BAD_MATCH";
    case EGL_BAD_PARAMETER:
      return "EGL_BAD_PARAMETER";
    case EGL_BAD_NATIVE_PIXMAP:
      return "EGL_BAD_NATIVE_PIXMAP";
    case EGL_BAD_NATIVE_WINDOW:
      return "EGL_BAD_NATIVE_WINDOW";
    case EGL_CONTEXT_LOST:
      return "EGL_CONTEXT_LOST";
    default:
      return "unknown EGL error";
    }
  }

  std::string eglDisplayFailureDetail(EGLint eglError, std::string_view loaderError) {
    std::string detail = eglError == EGL_SUCCESS
        ? "eglGetDisplay failed (no EGL error reported)"
        : std::format("eglGetDisplay failed ({} / 0x{:04x})", eglErrorName(eglError), static_cast<unsigned>(eglError));
    if (loaderError.empty()) {
      return detail;
    }

    detail += std::format(": EGL vendor library loading failed: {}", loaderError);
    if (loaderError.contains("GLIBC_") && loaderError.contains("/nix/store/")) {
      detail += ". This can indicate an incompatible NixOS graphics-driver/runtime closure; build Andromeda with the "
                "system nixpkgs (set andromeda.inputs.nixpkgs.follows = \"nixpkgs\")";
    }
    return detail;
  }

  bool hasExtension(const char* extensions, std::string_view name) {
    if (extensions == nullptr || name.empty()) {
      return false;
    }

    std::string_view list(extensions);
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

  // Null without EGL_KHR_no_config_context: a context made with one config cannot draw to a window of another.
  EGLConfig findConfigWithoutStencil(EGLDisplay display, EGLConfig base, std::vector<EGLint> attributes) {
    if (!hasExtension(eglQueryString(display, EGL_EXTENSIONS), "EGL_KHR_no_config_context")) {
      return nullptr;
    }
    const auto stencil = std::ranges::find(attributes, EGL_STENCIL_SIZE);
    *std::next(stencil) = 0;
    std::array<EGLConfig, 256> configs{};
    EGLint count = 0;
    if (eglChooseConfig(display, attributes.data(), configs.data(), static_cast<EGLint>(configs.size()), &count)
        != EGL_TRUE) {
      return nullptr;
    }
    const auto value = [display](EGLConfig config, EGLint attribute) {
      EGLint result = -1;
      eglGetConfigAttrib(display, config, attribute, &result);
      return result;
    };
    const auto end = configs.begin() + count;
    const auto found = std::find_if(configs.begin(), end, [&](EGLConfig config) {
      return value(config, EGL_STENCIL_SIZE) == 0
          && value(config, EGL_DEPTH_SIZE) == 0
          && std::ranges::all_of(
                 std::array{EGL_RED_SIZE, EGL_GREEN_SIZE, EGL_BLUE_SIZE, EGL_ALPHA_SIZE, EGL_SAMPLES},
                 [&](EGLint attribute) { return value(config, attribute) == value(base, attribute); }
          );
    });
    return found != end ? *found : nullptr;
  }

} // namespace

GlSharedContext::~GlSharedContext() { cleanup(); }

namespace {
  // EGLNativeDisplayType is a pointer under Mesa and an int under ANGLE on macOS, where only the default display exists.
  template <typename Native> Native toNativeDisplay(void* display) {
    if constexpr (std::is_pointer_v<Native>) {
      return reinterpret_cast<Native>(display);
    } else {
      return EGL_DEFAULT_DISPLAY;
    }
  }
} // namespace

void GlSharedContext::initialize(const Display& display, bool createSharedContext) {
  initialize(toNativeDisplay<EGLNativeDisplayType>(display.nativeDisplay()), createSharedContext);
}

void GlSharedContext::initialize(EGLNativeDisplayType display, bool createSharedContext) {
  const auto initStart = std::chrono::steady_clock::now();
  (void)dlerror();
#ifdef __APPLE__
  // ANGLE's default on macOS is its OpenGL backend, which presents nothing on macOS 27; Metal draws. A Mac whose
  // Metal ANGLE cannot use (a VM without a GPU) keeps the default.
  const auto getPlatformDisplay =
      reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
  const EGLint metal[] = {EGL_PLATFORM_ANGLE_TYPE_ANGLE, EGL_PLATFORM_ANGLE_TYPE_METAL_ANGLE, EGL_NONE};
  m_display = getPlatformDisplay != nullptr
      ? getPlatformDisplay(EGL_PLATFORM_ANGLE_ANGLE, reinterpret_cast<void*>(display), metal)
      : EGL_NO_DISPLAY;
  if (m_display != EGL_NO_DISPLAY && eglInitialize(m_display, nullptr, nullptr) != EGL_TRUE) {
    kLog.warn("ANGLE has no Metal display (EGL error 0x{:04x}); using its default", eglGetError());
    m_display = EGL_NO_DISPLAY;
  }
  if (m_display == EGL_NO_DISPLAY) {
    m_display = eglGetDisplay(display);
  }
#else
  m_display = eglGetDisplay(display);
#endif
  if (m_display == EGL_NO_DISPLAY) {
    const char* loaderError = dlerror();
    const std::string loaderDetail = loaderError != nullptr ? loaderError : "";
    throw std::runtime_error(eglDisplayFailureDetail(eglGetError(), loaderDetail));
  }
  initializeDisplay(EGL_WINDOW_BIT, createSharedContext);
  startup_metrics::recordEglInit(
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - initStart).count()
  );
}

void GlSharedContext::initializeSurfaceless() {
  const auto getPlatformDisplay =
      reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
  if (getPlatformDisplay == nullptr) {
    throw std::runtime_error("eglGetPlatformDisplayEXT is missing");
  }
  m_display = getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, nullptr, nullptr);
  if (m_display == EGL_NO_DISPLAY) {
    throw std::runtime_error(std::format("no surfaceless EGL display (EGL error 0x{:04x})", eglGetError()));
  }
  initializeDisplay(0, true);
}

void GlSharedContext::initializeDisplay(EGLint surfaceType, bool createSharedContext) {
  EGLint major = 0;
  EGLint minor = 0;
  if (eglInitialize(m_display, &major, &minor) != EGL_TRUE) {
    throw std::runtime_error("eglInitialize failed");
  }

  if (eglBindAPI(EGL_OPENGL_ES_API) != EGL_TRUE) {
    throw std::runtime_error("eglBindAPI failed");
  }

  EGLint configCount = 0;
  std::vector<EGLint> configAttributes(std::begin(kConfigAttributes), std::end(kConfigAttributes));
  configAttributes[1] = surfaceType;
  if (eglChooseConfig(m_display, configAttributes.data(), &m_config, 1, &configCount) != EGL_TRUE || configCount != 1) {
    throw std::runtime_error("eglChooseConfig failed");
  }
  m_configWithoutStencil = findConfigWithoutStencil(m_display, m_config, configAttributes);

  buildContextAttributes();
  if (m_configWithoutStencil != nullptr) {
    // Settled before any window exists: all contexts and windows of a share group follow this choice.
    m_spareContext = createContextWithCurrentAttributes(EGL_NO_CONTEXT);
    if (m_spareContext == EGL_NO_CONTEXT) {
      kLog.warn("eglCreateContext without a config failed ({:#x}); every window keeps a stencil buffer", eglGetError());
      m_configWithoutStencil = nullptr;
    }
  }

  m_sharedContextEnabled = createSharedContext;
  if (createSharedContext) {
    m_rootContext = createContext(EGL_NO_CONTEXT, "root");
    kLog.info("initialized EGL {}.{} with shared root context", major, minor);
  } else {
    // The first context costs 6-10 ms of driver setup; build it here, on the init worker, for the first surface.
    m_spareContext = createContext(EGL_NO_CONTEXT, "first");
    kLog.info("initialized EGL {}.{} without shared context (isolated GPU contexts)", major, minor);
  }
}

void GlSharedContext::recreateRootContext() {
  if (m_display == EGL_NO_DISPLAY) {
    throw std::runtime_error("cannot recreate EGL root context before initialization");
  }

  eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  if (m_rootContext != EGL_NO_CONTEXT) {
    eglDestroyContext(m_display, m_rootContext);
    m_rootContext = EGL_NO_CONTEXT;
  }
  if (m_spareContext != EGL_NO_CONTEXT) {
    eglDestroyContext(m_display, m_spareContext);
    m_spareContext = EGL_NO_CONTEXT;
  }
  if (m_sharedContextEnabled) {
    m_rootContext = createContext(EGL_NO_CONTEXT, "root recovery");
  }
  m_graphicsResetReported = false;
}

void GlSharedContext::buildContextAttributes() {
  const char* extensions = eglQueryString(m_display, EGL_EXTENSIONS);
  const bool hasRobustness = hasExtension(extensions, "EGL_EXT_create_context_robustness");
  const bool hasVideoMemoryPurge = hasExtension(extensions, "EGL_NV_robustness_video_memory_purge");

  m_contextAttributes.clear();
  m_contextAttributes.push_back(EGL_CONTEXT_CLIENT_VERSION);
  m_contextAttributes.push_back(2);
  if (hasRobustness) {
    m_contextAttributes.push_back(EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT);
    m_contextAttributes.push_back(EGL_LOSE_CONTEXT_ON_RESET_EXT);
  }
  if (hasRobustness && hasVideoMemoryPurge) {
    m_contextAttributes.push_back(EGL_GENERATE_RESET_ON_VIDEO_MEMORY_PURGE_NV);
    m_contextAttributes.push_back(EGL_TRUE);
  }
  m_contextAttributes.push_back(EGL_NONE);

  m_contextAttributesRobust = hasRobustness;
  m_resetNotificationEnabled = hasRobustness;
  m_videoMemoryPurgeNotificationEnabled = hasRobustness && hasVideoMemoryPurge;

  if (m_videoMemoryPurgeNotificationEnabled) {
    kLog.info("requesting robust EGL contexts with NVIDIA video-memory purge reset notification");
  } else if (m_resetNotificationEnabled) {
    kLog.info("requesting robust EGL contexts with graphics reset notification");
  } else {
    kLog.info("EGL robustness context extension unavailable; using plain GLES contexts");
  }
}

EGLContext GlSharedContext::createContext(EGLContext shareContext, std::string_view label) {
  if (shareContext == EGL_NO_CONTEXT && m_spareContext != EGL_NO_CONTEXT) {
    return std::exchange(m_spareContext, EGL_NO_CONTEXT);
  }
  EGLContext context = createContextWithCurrentAttributes(shareContext);
  if (context != EGL_NO_CONTEXT) {
    return context;
  }

  const EGLint robustError = eglGetError();
  if (!m_contextAttributesRobust || shareContext != EGL_NO_CONTEXT) {
    throw std::runtime_error(
        std::format("eglCreateContext ({}) failed (EGL error 0x{:04x})", label, static_cast<unsigned>(robustError))
    );
  }

  kLog.warn(
      "robust eglCreateContext ({}) failed (EGL error 0x{:04x}); retrying with plain GLES context", label,
      static_cast<unsigned>(robustError)
  );
  usePlainContextAttributes();
  context = createContextWithCurrentAttributes(shareContext);
  if (context == EGL_NO_CONTEXT) {
    throw std::runtime_error(
        std::format("eglCreateContext ({}) failed (EGL error 0x{:04x})", label, static_cast<unsigned>(eglGetError()))
    );
  }
  return context;
}

EGLContext GlSharedContext::createContextWithCurrentAttributes(EGLContext shareContext) const {
  const EGLConfig config = m_configWithoutStencil != nullptr ? EGL_NO_CONFIG_KHR : m_config;
  EGLContext context = eglCreateContext(m_display, config, shareContext, m_contextAttributes.data());
  if (context != EGL_NO_CONTEXT) {
    // Mesa submits GL work on its own "gdrv" thread, created with each context. The render thread waits for it, so it
    // shares that thread's real-time policy: at SCHED_OTHER a parallel build delays every frame.
    sys::shareSchedulingWithThreads("gdrv");
  }
  return context;
}

void GlSharedContext::usePlainContextAttributes() noexcept {
  m_contextAttributes.assign(
      kPlainContextAttributes, kPlainContextAttributes + (sizeof(kPlainContextAttributes) / sizeof(EGLint))
  );
  m_contextAttributesRobust = false;
  m_resetNotificationEnabled = false;
  m_videoMemoryPurgeNotificationEnabled = false;
}

void GlSharedContext::preloadPrograms(const std::string& appId, const std::function<void()>& started) const {
  if (appId.empty() || !hasSharedContext() || !makeCurrentSurfaceless()) {
    started();
    return;
  }
  ShaderProgram::preloadCached(appId, started);
  eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

bool GlSharedContext::makeCurrentSurfaceless() const {
  if (m_display == EGL_NO_DISPLAY || m_rootContext == EGL_NO_CONTEXT) {
    return true;
  }
  if (eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_rootContext) != EGL_TRUE) {
    // Genuine context loss (e.g. NVIDIA video-memory purge on resume) makes this fail. Skip the
    // GPU work rather than throwing across the C ABI; graphicsResetStatus() drives the rebuild.
    kLog.warn(
        "eglMakeCurrent (root, surfaceless) failed (EGL error 0x{:04x}); skipping GPU work",
        static_cast<unsigned>(eglGetError())
    );
    return false;
  }
  // Texture uploads run on the root context, so a hang there is only visible through the root's own status.
  const RenderGraphicsResetStatus status = currentGlContextResetStatus();
  if (status != RenderGraphicsResetStatus::NoError) {
    reportGraphicsReset(status, "root");
    return false;
  }
  return true;
}

void GlSharedContext::reportGraphicsReset(RenderGraphicsResetStatus status, std::string_view source) const {
  if (m_graphicsResetReported) {
    return;
  }
  m_graphicsResetReported = true;
  kLog.warn(
      "graphics reset detected on {} context: {}; scheduling context recovery", source, graphicsResetStatusName(status)
  );
  if (m_graphicsResetCallback) {
    m_graphicsResetCallback(status);
  }
}

RenderGraphicsResetStatus currentGlContextResetStatus() {
  static const GraphicsResetStatusProc proc = resolveGraphicsResetStatusProc();
  if (proc == nullptr) {
    return RenderGraphicsResetStatus::NoError;
  }
  switch (proc()) {
  case GL_NO_ERROR:
    return RenderGraphicsResetStatus::NoError;
  case GL_GUILTY_CONTEXT_RESET:
    return RenderGraphicsResetStatus::Guilty;
  case GL_INNOCENT_CONTEXT_RESET:
    return RenderGraphicsResetStatus::Innocent;
  case GL_UNKNOWN_CONTEXT_RESET:
    return RenderGraphicsResetStatus::Unknown;
  case GL_PURGED_CONTEXT_RESET_NV:
    return RenderGraphicsResetStatus::Purged;
  default:
    return RenderGraphicsResetStatus::Other;
  }
}

void GlSharedContext::cleanup() {
  if (m_display == EGL_NO_DISPLAY) {
    return;
  }

  eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);

  if (m_rootContext != EGL_NO_CONTEXT) {
    eglDestroyContext(m_display, m_rootContext);
    m_rootContext = EGL_NO_CONTEXT;
  }

  eglTerminate(m_display);
  m_display = EGL_NO_DISPLAY;
  m_config = nullptr;
  m_configWithoutStencil = nullptr;
  m_contextAttributes.clear();
  m_contextAttributesRobust = false;
  m_resetNotificationEnabled = false;
  m_videoMemoryPurgeNotificationEnabled = false;
  m_graphicsResetReported = false;
}
