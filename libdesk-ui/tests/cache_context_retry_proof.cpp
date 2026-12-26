#include "render/core/shared_texture_cache.h"
#include "render/gl_shared_context.h"

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <cairo.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <poll.h>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;

namespace {
void require(bool value, const char* message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

struct TempPicture {
  std::filesystem::path dir;
  TempPicture() {
    char name[] = "/tmp/andromeda-cache-context-XXXXXX";
    const char* made = mkdtemp(name);
    require(made != nullptr, "mkdtemp failed");
    dir = made;
    cairo_surface_t* image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 16, 16);
    cairo_t* cr = cairo_create(image);
    cairo_set_source_rgb(cr, 1., 0., 0.);
    cairo_paint(cr);
    const auto status = cairo_surface_write_to_png(image, (dir / "red.png").c_str());
    cairo_destroy(cr);
    cairo_surface_destroy(image);
    require(status == CAIRO_STATUS_SUCCESS, "write PNG");
  }
  ~TempPicture() { std::error_code ec; std::filesystem::remove_all(dir, ec); }
};

bool dispatchOnce(SharedTextureCache& cache, int timeoutMs) {
  std::vector<pollfd> fds;
  const std::size_t start = cache.addPollFds(fds);
  require(start < fds.size(), "no cache wake fd");
  const int requested = cache.pollTimeoutMs();
  const int effective = requested >= 0 ? std::min(requested, timeoutMs) : timeoutMs;
  const int result = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), effective);
  require(result >= 0, "poll failed");
  if (result > 0 || (requested >= 0 && requested <= timeoutMs)) {
    cache.dispatch(fds, start);
    return true;
  }
  return false;
}

void checkRed(GlSharedContext& gl, const TextureHandle& texture) {
  require(gl.makeCurrentSurfaceless() && texture.valid(), "valid texture and current context");
  require(texture.width == 16 && texture.height == 16, "correct requested image dimensions");
  GLuint fbo = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture.id.value(), 0);
  require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "texture FBO complete");
  std::array<unsigned char, 4> pixel{};
  glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
  require(pixel == std::array<unsigned char, 4>{255, 0, 0, 255}, "decoded red pixel");
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
}
} // namespace

int main() {
  try {
    TempPicture image;
    GlSharedContext gl;
    gl.initializeSurfaceless();
    require(gl.makeCurrentSurfaceless(), "initial EGL context");
    std::cout << "CACHE_RENDERER " << reinterpret_cast<const char*>(glGetString(GL_RENDERER)) << '\n';
    require(eglMakeCurrent(gl.display(), EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE, "unbind main");
    SharedTextureCache cache;
    cache.initialize(&gl);
    std::promise<bool> bound;
    auto boundFuture = bound.get_future();
    std::promise<void> release;
    auto releaseFuture = release.get_future();
    std::jthread owner([&] {
      const bool ok = eglBindAPI(EGL_OPENGL_ES_API) == EGL_TRUE
          && eglMakeCurrent(gl.display(), EGL_NO_SURFACE, EGL_NO_SURFACE, gl.rootContext()) == EGL_TRUE;
      bound.set_value(ok);
      if (ok) {
        (void)releaseFuture.wait_for(8s);
        (void)eglMakeCurrent(gl.display(), EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      }
    });
    require(boundFuture.wait_for(2s) == std::future_status::ready && boundFuture.get(), "worker owns root");
    require(eglGetCurrentContext() == EGL_NO_CONTEXT, "main has no context");
    const bool attempted = eglMakeCurrent(gl.display(), EGL_NO_SURFACE, EGL_NO_SURFACE, gl.rootContext()) == EGL_TRUE;
    const EGLint error = eglGetError();
    require(!attempted && error == EGL_BAD_ACCESS, "transient bind denied while worker owns root");
    int callbacks = 0;
    const SharedTextureRequest request{.path = (image.dir / "red.png").string()};
    auto lease = cache.acquire(request, nullptr, [&] { ++callbacks; });
    require(!lease.empty(), "cache lease acquired");
    require(dispatchOnce(cache, 3000), "decode completion wake");
    require(!lease.texture().valid() && !lease.failed() && callbacks == 0, "not committed during denied bind");
    release.set_value();
    owner.join();
    require(gl.makeCurrentSurfaceless(), "root binds again after worker releases");
    const auto deadline = std::chrono::steady_clock::now() + 500ms;
    while (!lease.texture().valid() && !lease.failed() && std::chrono::steady_clock::now() < deadline) {
      (void)dispatchOnce(cache, 50);
    }
    const bool automatic = lease.texture().valid();
    std::cout << "CACHE_AUTOMATIC_RETURN " << automatic << " FAILED " << lease.failed() << " CALLBACKS " << callbacks << '\n';
    if (!automatic) {
      require(!lease.failed(), "temporary failure should not become a permanent decode failure");
      // A deliberate recovery control, not an inferred natural retry.
      cache.reloadResidentTextures();
      const auto retryDeadline = std::chrono::steady_clock::now() + 3s;
      while (!lease.texture().valid() && !lease.failed() && std::chrono::steady_clock::now() < retryDeadline) {
        (void)dispatchOnce(cache, 100);
      }
    }
    checkRed(gl, lease.texture());
    require(callbacks == 1, "exactly one successful delivery");
    std::cout << "CACHE_EXPLICIT_RELOAD_CONTROL " << !automatic << " PIXEL_EXACT 1 CALLBACKS " << callbacks << '\n';
    lease.reset();
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "proof: %s\n", e.what());
    return 1;
  }
}
