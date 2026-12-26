#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include "render/core/texture_handle.h"
#include "render/programs/image_program.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace {
constexpr int kWidth = 800;
constexpr int kHeight = 600;
constexpr int kCount = 70;

void check(bool ok, const char* what) {
  if (!ok) {
    throw std::runtime_error(what);
  }
}

struct Icon {
  int width = 0;
  int height = 0;
  bool premultiplied = false;
  GLuint id = 0;
  std::vector<std::uint8_t> data;
};

void configure(bool mipmap) {
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mipmap ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

std::size_t layerBytes(int width, int height, bool mipmap) {
  std::size_t bytes = 0;
  for (;;) {
    bytes += static_cast<std::size_t>(width) * height * 4U;
    if (!mipmap || (width == 1 && height == 1)) return bytes;
    width = std::max(1, width / 2);
    height = std::max(1, height / 2);
  }
}

void inventory(const char* phase) {
  glFinish();
  std::map<std::string, std::vector<std::string>> clients;
  for (const auto& file : std::filesystem::directory_iterator("/proc/self/fdinfo")) {
    std::ifstream in(file.path());
    std::string line, client, device;
    std::vector<std::string> fields;
    while (std::getline(in, line)) {
      if (!line.starts_with("drm-")) {
        continue;
      }
      if (line.starts_with("drm-client-id:")) client = line;
      if (line.starts_with("drm-pdev:")) device = line;
      if (line.starts_with("drm-driver:") || line.starts_with("drm-total-")
          || line.starts_with("drm-resident-") || line.starts_with("drm-shared-")
          || line.starts_with("drm-purgeable-") || line.starts_with("drm-active-")
          || line.starts_with("drm-memory-")) {
        fields.push_back(line);
      }
    }
    if (!client.empty()) clients.try_emplace(device + ":" + client, std::move(fields));
  }
  std::printf("VIEW_INVENTORY phase=%s clients=%zu\n", phase, clients.size());
  for (const auto& [key, fields] : clients) {
    std::printf("VIEW_CLIENT phase=%s key=%s\n", phase, key.c_str());
    for (const auto& field : fields) std::puts(field.c_str());
  }
}
} // namespace

int main(int argc, char** argv) {
  check(argc == 3, "usage: icon_texture_view_proof MODE RAW");
  const int mode = std::stoi(argv[1]);
  check(mode == 0 || mode == 1 || mode == 3 || mode == 4, "unexpected mode");
  const bool views = mode == 1 || mode == 3;
  const bool uniform = std::getenv("ANDROMEDA_ICON_VIEW_SQUARE48") != nullptr;
  const bool mipmap = std::getenv("ANDROMEDA_ICON_VIEW_MIPMAP") != nullptr;
  std::ofstream out(argv[2], std::ios::binary);
  check(static_cast<bool>(out), "open output");

  const EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
  EGLint major = 0, minor = 0;
  check(display != EGL_NO_DISPLAY && eglInitialize(display, &major, &minor) && eglBindAPI(EGL_OPENGL_ES_API), "EGL init");
  const EGLint configAttrs[] = {
      EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE
  };
  EGLConfig config = nullptr;
  EGLint count = 0;
  check(eglChooseConfig(display, configAttrs, &config, 1, &count) && count == 1, "EGL config");
  const EGLint pbufferAttrs[] = {EGL_WIDTH, kWidth, EGL_HEIGHT, kHeight, EGL_NONE};
  const EGLint contextAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  const EGLSurface surface = eglCreatePbufferSurface(display, config, pbufferAttrs);
  const EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttrs);
  check(surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT && eglMakeCurrent(display, surface, surface, context), "EGL context");

  const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
  const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  const char* rawExtensions = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
  check(renderer && version && rawExtensions, "GL strings");
  const std::string_view extensions(rawExtensions);
  const bool oes = extensions.find("GL_OES_texture_view") != std::string_view::npos;
  const bool ext = extensions.find("GL_EXT_texture_view") != std::string_view::npos;
  std::printf("VIEW_DEVICE renderer=%s version=%s OES=%d EXT=%d\n", renderer, version, oes, ext);
  if (std::getenv("ANDROMEDA_ICON_VIEW_REQUIRE_HD520")) {
    check(std::string_view(renderer).find("HD Graphics 520") != std::string_view::npos, "expected HD520, no fallback");
  }

  ImageProgram program;
  program.ensureInitialized();
  inventory("context");
  std::mt19937 rng(83014);
  std::vector<Icon> icons;
  std::size_t rawBytes = 0;
  constexpr std::array sizes{16, 24, 32, 48, 64, 80};
  for (int i = 0; i < kCount; ++i) {
    Icon icon;
    icon.width = uniform ? 48 : sizes[rng() % sizes.size()];
    icon.height = uniform ? 48 : sizes[rng() % sizes.size()];
    icon.premultiplied = i % 4 == 0;
    icon.data.resize(static_cast<std::size_t>(icon.width) * icon.height * 4);
    rawBytes += icon.data.size();
    for (std::size_t j = 0; j < icon.data.size(); j += 4) {
      const unsigned alpha = rng() % 256;
      icon.data[j + 3] = static_cast<std::uint8_t>(alpha);
      for (int c = 0; c < 3; ++c) {
        const unsigned value = rng() % 256;
        icon.data[j + c] = static_cast<std::uint8_t>(icon.premultiplied ? value * alpha / 255 : value);
      }
    }
    icons.push_back(std::move(icon));
  }

  std::vector<GLuint> backing;
  std::size_t storageBytes = 0;
  if (!views) {
    for (auto& icon : icons) {
      glGenTextures(1, &icon.id);
      glBindTexture(GL_TEXTURE_2D, icon.id);
      configure(mipmap);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, icon.width, icon.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, icon.data.data());
      check(glGetError() == GL_NO_ERROR, "standalone upload");
      if (mipmap) glGenerateMipmap(GL_TEXTURE_2D);
      check(glGetError() == GL_NO_ERROR, "standalone mipmap");
      storageBytes += layerBytes(icon.width, icon.height, mipmap);
    }
  } else {
    check(oes || ext, "texture view extension unavailable");
    using View = void (*)(GLuint, GLenum, GLuint, GLenum, GLuint, GLuint, GLuint, GLuint);
    const auto view = reinterpret_cast<View>(eglGetProcAddress(oes ? "glTextureViewOES" : "glTextureViewEXT"));
    check(view, "texture view entry point");
    std::map<std::pair<int, int>, std::vector<std::size_t>> groups;
    for (std::size_t i = 0; i < icons.size(); ++i) {
      groups[{icons[i].width, icons[i].height}].push_back(i);
    }
    // Fixed layer buckets model online allocation; zero uses the favourable exact-count control.
    const char* rawBucket = std::getenv("ANDROMEDA_ICON_VIEW_BUCKET");
    const int bucket = rawBucket ? std::stoi(rawBucket) : 0;
    check(bucket >= 0 && bucket <= 32, "invalid bucket");
    for (const auto& [extent, group] : groups) {
      const std::size_t step = bucket > 0 ? static_cast<std::size_t>(bucket) : group.size();
      for (std::size_t start = 0; start < group.size(); start += step) {
        const auto end = std::min(start + step, group.size());
        GLuint parent = 0;
        glGenTextures(1, &parent);
        glBindTexture(GL_TEXTURE_2D_ARRAY, parent);
        const unsigned levels = mipmap ? std::bit_width(static_cast<unsigned>(std::max(extent.first, extent.second))) : 1U;
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, static_cast<GLsizei>(levels), GL_RGBA8, extent.first, extent.second,
                       static_cast<GLsizei>(step));
        storageBytes += step * layerBytes(extent.first, extent.second, mipmap);
        check(glGetError() == GL_NO_ERROR, "array storage");
        backing.push_back(parent);
        for (std::size_t j = start; j < end; ++j) {
          auto& icon = icons[group[j]];
          const auto layer = static_cast<GLint>(j - start);
          glBindTexture(GL_TEXTURE_2D_ARRAY, parent);
          glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, layer, icon.width, icon.height, 1,
                          GL_RGBA, GL_UNSIGNED_BYTE, icon.data.data());
          check(glGetError() == GL_NO_ERROR, "layer upload");
          glGenTextures(1, &icon.id);
          view(icon.id, GL_TEXTURE_2D, parent, GL_RGBA8, 0, levels, static_cast<GLuint>(layer), 1);
          check(glGetError() == GL_NO_ERROR, "texture view");
          glBindTexture(GL_TEXTURE_2D, icon.id);
          configure(mipmap);
          check(glGetError() == GL_NO_ERROR, "view configure");
          if (mipmap) glGenerateMipmap(GL_TEXTURE_2D);
          check(glGetError() == GL_NO_ERROR, "view mipmap");
        }
      }
    }
  }
  std::printf("VIEW_ALLOC mode=%d uniform=%d mipmap=%d raw_bytes=%zu storage_bytes=%zu parent_arrays=%zu\n",
              mode, uniform, mipmap, rawBytes, storageBytes, backing.size());
  inventory("uploaded");
  if (std::getenv("ANDROMEDA_ICON_VIEW_DROP_PARENT")) {
    for (auto id : backing) glDeleteTextures(1, &id);
    backing.clear();
    inventory("parents_deleted");
  }
  glViewport(0, 0, kWidth, kHeight);
  glEnable(GL_BLEND);
  glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kWidth) * kHeight * 4);
  for (int f = 0; f < 16; ++f) {
    glClearColor(.1F, .2F, .3F, .6F);
    glClear(GL_COLOR_BUFFER_BIT);
    for (int i = 0; i < kCount; ++i) {
      const auto& icon = icons[static_cast<std::size_t>((i * 17 + f * 13) % kCount)];
      const float x = 8 + (i % 10) * 79.F + (f % 3) * .25F;
      const float y = 5 + (i / 10) * 85.F + (f % 4) * .25F;
      auto transform = Mat3::translation(x, y);
      if (f % 4 == 3) {
        const auto rot = Mat3::rotation(.07F);
        transform.m[0] = rot.m[0]; transform.m[1] = rot.m[1];
        transform.m[3] = rot.m[3]; transform.m[4] = rot.m[4];
      }
      std::array<float,4> uv{0,0,1,1};
      if (f % 4 == 1) uv = {.1F,.15F,.8F,.7F};
      if (f % 4 == 2) uv = {1,0,-1,1};
      if (mode == 3 || mode == 4) uv = {-.08F,-.1F,1.2F,1.2F};
      ImageScrim scrim;
      scrim.enabled = i % 4 == 2;
      scrim.direction = i % 2 ? GradientDirection::Vertical : GradientDirection::Horizontal;
      for (int j = 0; j < 4; ++j) scrim.stops[j] = {j/3.F, Color{.1F*j,.15F*(f%3),.3F,.2F+j*.1F}};
      ImageFade fade{{5.F,10.F,25.F,31.F}, i % 3 == 1};
      program.draw(TextureId(icon.id), kWidth, kHeight, mipmap ? 17.F+(f%3)*14.2F : 43.F+(f%3)*5.2F,
                   mipmap ? 19.F+(f%4)*12.1F : 61.F,
                   {.88F,.6F+(i%4)*.06F,.9F,.95F}, i%3==0, i%3==1, .8F-(f%4)*.1F,
                   f%3==0?0.F:6.F+(i%3), {.2F,.3F,.9F,.7F}, float(i%3), f%3, icon.width, icon.height,
                   transform, scrim, uv, icon.premultiplied, fade);
    }
    glReadPixels(0, 0, kWidth, kHeight, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    check(glGetError() == GL_NO_ERROR, "readback");
    out.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    check(static_cast<bool>(out), "write readback");
  }
  inventory("rendered");
  for (auto& icon : icons) glDeleteTextures(1, &icon.id);
  for (auto id : backing) glDeleteTextures(1, &id);
  inventory("deleted");
  program.destroy();
  check(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT), "unbind");
  check(eglDestroyContext(display, context) && eglDestroySurface(display, surface) && eglTerminate(display), "teardown");
  std::puts("VIEW_PROOF frames=16 complete");
}
