#include "render/programs/image_program.h"
#include "render/core/texture_handle.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
  constexpr int kWidth = 64;
  constexpr int kHeight = 48;
  constexpr int kTextureSize = 16;

  void require(bool condition, const char* message) {
    if (!condition) {
      throw std::runtime_error(message);
    }
  }

  struct Context {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;

    bool open() {
      auto getPlatformDisplay = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
          eglGetProcAddress("eglGetPlatformDisplayEXT"));
      constexpr EGLenum surfaceless = 0x31DD; // EGL_PLATFORM_SURFACELESS_MESA
      if (getPlatformDisplay == nullptr) {
        return false;
      }
      display = getPlatformDisplay(surfaceless, EGL_DEFAULT_DISPLAY, nullptr);
      if (display == EGL_NO_DISPLAY || eglInitialize(display, nullptr, nullptr) != EGL_TRUE
          || eglBindAPI(EGL_OPENGL_ES_API) != EGL_TRUE) {
        return false;
      }
      constexpr EGLint attributes[] = {
          EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE,
      };
      EGLConfig config{};
      EGLint count = 0;
      if (eglChooseConfig(display, attributes, &config, 1, &count) != EGL_TRUE || count != 1) {
        return false;
      }
      constexpr EGLint pbuffer[] = {EGL_WIDTH, kWidth, EGL_HEIGHT, kHeight, EGL_NONE};
      constexpr EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
      surface = eglCreatePbufferSurface(display, config, pbuffer);
      context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
      return surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT
          && eglMakeCurrent(display, surface, surface, context) == EGL_TRUE;
    }

    void close() {
      if (display != EGL_NO_DISPLAY) {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (context != EGL_NO_CONTEXT) {
          eglDestroyContext(display, context);
        }
        if (surface != EGL_NO_SURFACE) {
          eglDestroySurface(display, surface);
        }
        eglTerminate(display);
      }
      display = EGL_NO_DISPLAY;
      context = EGL_NO_CONTEXT;
      surface = EGL_NO_SURFACE;
    }

    ~Context() { close(); }
  };

  using Pixels = std::array<std::uint8_t, kWidth * kHeight * 4>;

  Pixels draw(ImageProgram& image, GLuint texture, int key) {
    glClearColor(0.15F, 0.22F, 0.11F, 0.8F);
    glClear(GL_COLOR_BUFFER_BIT);
    const ShaderClip clip{.axes = {1, 0, 0, 1}, .box = {-2, -1, 55, 42}, .radii = {4, 7, 3, 2}};
    if (key % 3 == 0) {
      ShaderProgram::setClips(std::span<const ShaderClip>(&clip, 1));
    } else {
      ShaderProgram::setClips({});
    }
    ImageScrim scrim;
    scrim.enabled = key % 2 == 0;
    scrim.direction = key % 3 == 0 ? GradientDirection::Vertical : GradientDirection::Horizontal;
    for (int i = 0; i < 4; ++i) {
      scrim.stops[static_cast<std::size_t>(i)] = {
          static_cast<float>(i) / 3.0F, {0.2F, static_cast<float>(key % 5) / 5.0F, 0.3F, 0.5F}};
    }
    const ImageFade fade{key % 3 == 0 ? std::array<float, 4>{} : std::array{2.0F, 5.0F, 15.0F, 22.0F}, key % 2 == 1};
    image.ensureInitialized();
    image.draw(
        TextureId(texture), kWidth, kHeight, 40.0F - static_cast<float>(key % 4), 32.0F,
        {0.9F, 0.7F, 0.4F, 0.8F}, key % 4 == 0, key % 3 == 1, 0.9F - static_cast<float>(key % 3) * 0.1F,
        static_cast<float>(key % 6), {0.1F, static_cast<float>(key % 7) / 7.0F, 0.9F, 0.7F},
        static_cast<float>(key % 3), key % 3, kTextureSize + key % 3, kTextureSize, Mat3::translation(3.25F + static_cast<float>(key % 3), 4.5F), scrim,
        {0.02F, 0.01F, 0.97F, 0.95F}, key % 5 == 0, fade);
    glFinish();
    require(glGetError() == GL_NO_ERROR, "image draw failed");
    Pixels pixels{};
    glReadPixels(0, 0, kWidth, kHeight, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    require(glGetError() == GL_NO_ERROR, "image readback failed");
    return pixels;
  }

  GLuint makeTexture(int variant) {
    std::array<std::uint8_t, kTextureSize * kTextureSize * 4> rgba{};
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
      rgba[i] = static_cast<std::uint8_t>(i + static_cast<std::size_t>(variant * 19));
      rgba[i + 1] = static_cast<std::uint8_t>(i * 3);
      rgba[i + 2] = static_cast<std::uint8_t>(i * 7);
      rgba[i + 3] = static_cast<std::uint8_t>(64 + i % 192);
    }
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kTextureSize, kTextureSize, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    require(glGetError() == GL_NO_ERROR, "texture creation failed");
    return texture;
  }
} // namespace

int main(int argc, char** argv) {
  const bool requireHd520 = argc == 2 && std::string_view(argv[1]) == "--require-hd520";
  Context context;
  if (!context.open()) {
    std::fprintf(stderr, "SKIP: surfaceless OpenGL ES context unavailable\n");
    return 77;
  }
  try {
    ImageProgram retained[2];
    for (int session = 0; session < 2; ++session) {
      const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
      require(renderer != nullptr, "no GL renderer information");
      const std::string_view name(renderer);
      std::printf("GL renderer: %s\n", renderer);
      if (requireHd520) {
        require(name.find("Intel") != std::string_view::npos
                    && (name.find("520") != std::string_view::npos || name.find("SKL") != std::string_view::npos),
                "native HD520 was not selected");
      }
      glViewport(0, 0, kWidth, kHeight);
      glEnable(GL_BLEND);
      glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
      const std::array textures{makeTexture(0), makeTexture(1)};
      std::size_t round = 0;
      for (int key : {1, 5, 6, 7, 0, 6, 3, 4, 4, 2, 9, 9, 13, 13, 0, 8, 7, 1, 0, 5}) {
        if (key == 13) {
          retained[0].destroy();
        }
        // Alternate ownership independently of key parity, so each program crosses feature on/off boundaries.
        auto& active = retained[(round++) % 2];
        const auto got = draw(active, textures[static_cast<std::size_t>(key % 2)], key);
        // Fresh program forces every owned uniform to be sent; the retained one must match it exactly.
        ImageProgram fresh;
        const auto expected = draw(fresh, textures[static_cast<std::size_t>(key % 2)], key);
        fresh.destroy();
        require(got == expected, "cached image differs from newly linked program");
      }
      glDeleteTextures(2, textures.data());
      ShaderProgram::setClips({});
      if (session == 0) {
        for (auto& p : retained) {
          p.abandon();
        }
        context.close();
        require(context.open(), "replacement EGL context unavailable");
      } else {
        for (auto& p : retained) {
          p.destroy();
        }
      }
    }
    std::puts("PASS: cached image state matches a newly initialized program across interleaving and context recreation.");
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
  }
}
