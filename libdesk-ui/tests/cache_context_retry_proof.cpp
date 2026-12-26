#include "render/core/shared_texture_cache.h"
#include "render/core/texture_retry_budget.h"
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

void checkPixel(GlSharedContext& gl, const TextureHandle& texture, std::array<unsigned char, 4> expected) {
  require(gl.makeCurrentSurfaceless() && texture.valid(), "valid texture and current context");
  require(texture.width == 16 && texture.height == 16, "correct requested image dimensions");
  GLuint fbo = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture.id.value(), 0);
  require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "texture FBO complete");
  std::array<unsigned char, 4> pixel{};
  glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
  require(pixel == expected, "decoded pixel");
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
}
} // namespace

int main() {
  try {
    // A small allocation-only control uses the exact admission helper without allocating large images.
    std::vector<std::uint8_t> first(64), second(64);
    first.resize(4);
    second.resize(4);
    std::vector<std::uint8_t> retained = std::move(first);
    const std::size_t budget = retained.capacity() + second.capacity() - 1;
    std::size_t used = 0;
    require(texture_retry_budget::charge(used, retained, budget) && used == retained.capacity(), "shrunk vector charges retained capacity");
    require(!texture_retry_budget::charge(used, second, budget) && used == retained.capacity(), "over-budget retained allocation rejected");
    std::vector<std::uint8_t>{}.swap(retained);
    used = 0;
    require(texture_retry_budget::charge(used, retained, budget) && texture_retry_budget::charge(used, second, budget)
            && used == second.capacity(), "released allocation makes budget reusable");
    std::cout << "CACHE_RETRY_CAPACITY_BUDGET_PASS\n";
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
    const auto sourceGeneration = imageFileGeneration((image.dir / "red.png").string());
    require(sourceGeneration.has_value(), "original source generation");
    const SharedTextureRequest request{.path = (image.dir / "red.png").string(), .generation = sourceGeneration};
    auto lease = cache.acquire(request, nullptr, [&] { ++callbacks; });
    require(!lease.empty(), "cache lease acquired");
    require(dispatchOnce(cache, 3000), "decode completion wake");
    require(!lease.texture().valid() && !lease.failed() && callbacks == 0, "not committed during denied bind");
    const auto busyDeadline = std::chrono::steady_clock::now() + 200ms;
    while (std::chrono::steady_clock::now() < busyDeadline) {
      (void)dispatchOnce(cache, 30);
      require(!lease.texture().valid() && !lease.failed() && callbacks == 0, "busy retries do not deliver pixels");
    }
    const bool expectRetry = std::getenv("ANDROMEDA_EXPECT_RETRY") != nullptr;
    if (expectRetry) {
      // The return must use the already decoded red pixels even if the source has since changed.
      cairo_surface_t* imageSurface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 16, 16);
      cairo_t* cr = cairo_create(imageSurface);
      cairo_set_source_rgb(cr, 0., 0., 1.);
      cairo_paint(cr);
      const auto status = cairo_surface_write_to_png(imageSurface, (image.dir / "red.png").c_str());
      cairo_destroy(cr);
      cairo_surface_destroy(imageSurface);
      require(status == CAIRO_STATUS_SUCCESS, "replace source with blue");
    }
    release.set_value();
    owner.join();
    require(gl.makeCurrentSurfaceless(), "root binds again after worker releases");
    const auto deadline = std::chrono::steady_clock::now() + 500ms;
    while (!lease.texture().valid() && !lease.failed() && std::chrono::steady_clock::now() < deadline) {
      (void)dispatchOnce(cache, 50);
    }
    const bool automatic = lease.texture().valid();
    std::cout << "CACHE_AUTOMATIC_RETURN " << automatic << " FAILED " << lease.failed() << " CALLBACKS " << callbacks << '\n';
    if (expectRetry) {
      require(automatic, "transient context conflict must recover without explicit reload");
    }
    if (!automatic) {
      require(!lease.failed(), "temporary failure should not become a permanent decode failure");
      // A deliberate recovery control, not an inferred natural retry.
      cache.reloadResidentTextures();
      const auto retryDeadline = std::chrono::steady_clock::now() + 3s;
      while (!lease.texture().valid() && !lease.failed() && std::chrono::steady_clock::now() < retryDeadline) {
        (void)dispatchOnce(cache, 100);
      }
    }
    checkPixel(gl, lease.texture(), {255, 0, 0, 255});
    require(lease.sourceGeneration() == sourceGeneration, "retry carries actual decoded generation");
    require(callbacks == 1, "exactly one successful delivery");
    std::cout << "CACHE_EXPLICIT_RELOAD_CONTROL " << !automatic << " PIXEL_EXACT 1 CALLBACKS " << callbacks << '\n';
    lease.reset();
    if (expectRetry) {
      const auto nextGeneration = imageFileGeneration(request.path);
      require(nextGeneration && nextGeneration != sourceGeneration, "rewritten file has new generation");
      const SharedTextureRequest nextRequest{.path = request.path, .generation = nextGeneration};
      for (const bool cancel : {true, false}) {
        require(eglMakeCurrent(gl.display(), EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE, "unbind");
        std::promise<bool> secondBound;
        auto secondBoundFuture = secondBound.get_future();
        std::promise<void> secondRelease;
        auto secondReleaseFuture = secondRelease.get_future();
        std::jthread secondOwner([&] {
          const bool ok = eglBindAPI(EGL_OPENGL_ES_API) == EGL_TRUE
              && eglMakeCurrent(gl.display(), EGL_NO_SURFACE, EGL_NO_SURFACE, gl.rootContext()) == EGL_TRUE;
          secondBound.set_value(ok);
          if (ok) {
            (void)secondReleaseFuture.wait_for(8s);
            (void)eglMakeCurrent(gl.display(), EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
          }
        });
        require(secondBoundFuture.wait_for(2s) == std::future_status::ready && secondBoundFuture.get(), "second worker owns root");
        int delivered = 0;
        auto pending = cache.acquire(nextRequest, nullptr, [&] { ++delivered; });
        require(dispatchOnce(cache, 3000), "second decode wake");
        require(!pending.texture().valid() && !pending.failed() && delivered == 0, "second busy load");
        if (cancel) {
          pending.reset();
          require(cache.pollTimeoutMs() == -1 && delivered == 0, "cancel drops retry and stops timer");
        } else {
          const auto limit = std::chrono::steady_clock::now() + 6s;
          while (!pending.failed() && std::chrono::steady_clock::now() < limit) {
            (void)dispatchOnce(cache, 100);
          }
          require(pending.failed() && !pending.texture().valid() && delivered == 1, "persistent busy becomes explicit failure");
          require(cache.pollTimeoutMs() == -1, "persistent failure stops timer");
        }
        secondRelease.set_value();
        secondOwner.join();
        require(gl.makeCurrentSurfaceless(), "bind after second release");
        if (!cancel) {
          cache.reloadResidentTextures();
          const auto limit = std::chrono::steady_clock::now() + 3s;
          while (!pending.texture().valid() && !pending.failed() && std::chrono::steady_clock::now() < limit) {
            (void)dispatchOnce(cache, 100);
          }
          checkPixel(gl, pending.texture(), {0, 0, 255, 255});
          require(pending.sourceGeneration() == nextGeneration, "explicit recovery carries new generation");
          require(delivered == 2, "explicit recovery after bounded failure");
          pending.reset();
        }
      }
      std::cout << "CACHE_RETRY_CANCEL_AND_TIMEOUT_RECOVERY_PASS\n";
    }
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "proof: %s\n", e.what());
    return 1;
  }
}
