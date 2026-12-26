#include "render/core/texture_handle.h"
#include "render/gl_shared_context.h"
#include "render/programs/image_program.h"
#include "render/render_context.h"
#include "render/render_target.h"

#include <GLES2/gl2.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
  constexpr int kSide = 48;
  using Pixels = std::array<std::uint8_t, kSide * kSide * 4>;

  void check(bool ok, std::string_view message) {
    if (!ok) {
      throw std::runtime_error(std::string(message));
    }
  }

  struct Draw {
    Color tint = {1, 1, 1, 1};
    Color border = {1, 0, 0, 1};
    float borderWidth = 0;
    int fit = 0;
    float texW = 8;
    float texH = 4;
    bool mono = false;
    bool mask = false;
    bool premult = false;
    ImageScrim scrim;
    ImageFade fade;
  };

  struct Fixture {
    GlSharedContext shared;
    RenderContext context;
    RenderTarget target;
    GLuint fbo = 0;
    GLuint texture = 0;
    GLuint picture = 0;

    Fixture() {
      shared.initializeSurfaceless();
      context.initialize(shared);
      target.createOffscreen(context);
      target.setContentScale(1.0F);
      target.setLogicalSize(kSide, kSide);
      target.resize(kSide, kSide);
      check(target.isReady() && context.makeCurrent(target), "offscreen context");
      glBindBuffer(GL_ARRAY_BUFFER, 0);
      glGenFramebuffers(1, &fbo);
      glGenTextures(1, &texture);
      glGenTextures(1, &picture);
      glBindTexture(GL_TEXTURE_2D, texture);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kSide, kSide, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
      check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "test framebuffer");
      std::array<std::uint8_t, 8 * 4 * 4> rgba{};
      for (std::size_t i = 0; i < rgba.size(); i += 4) {
        rgba[i] = static_cast<std::uint8_t>((i * 17) % 256);
        rgba[i + 1] = static_cast<std::uint8_t>((i * 29 + 127) % 256);
        rgba[i + 2] = static_cast<std::uint8_t>((i * 11 + 41) % 256);
        rgba[i + 3] = static_cast<std::uint8_t>(128 + i % 128);
      }
      glBindTexture(GL_TEXTURE_2D, picture);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      check(glGetError() == GL_NO_ERROR, "test texture");
    }

    ~Fixture() {
      glUseProgram(0);
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      glBindTexture(GL_TEXTURE_2D, 0);
      glDeleteFramebuffers(1, &fbo);
      glDeleteTextures(1, &texture);
      glDeleteTextures(1, &picture);
      target.destroy();
      context.cleanup();
      shared.cleanup();
    }

    Pixels draw(ImageProgram& program, const Draw& d) {
      program.ensureInitialized();
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      glViewport(0, 0, kSide, kSide);
      glDisable(GL_SCISSOR_TEST);
      glEnable(GL_BLEND);
      glBlendEquation(GL_FUNC_ADD);
      glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glClearColor(0.11F, 0.18F, 0.27F, 1.0F);
      glClear(GL_COLOR_BUFFER_BIT);
      program.draw(TextureId(picture), kSide, kSide, 42, 42, d.tint, d.mono, d.mask, 0.75F, 3.0F,
          d.border, d.borderWidth, d.fit, d.texW, d.texH, Mat3::translation(3, 3), d.scrim,
          {0, 0, 1, 1}, d.premult, d.fade);
      Pixels pixels{};
      glReadPixels(0, 0, kSide, kSide, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
      check(glGetError() == GL_NO_ERROR, "image draw/readback");
      return pixels;
    }
  };

  void useScrim(Draw& draw, bool second) {
    draw.scrim.enabled = true;
    draw.scrim.direction = second ? GradientDirection::Vertical : GradientDirection::Horizontal;
    for (std::size_t i = 0; i < 4; ++i) {
      draw.scrim.stops[i] = {static_cast<float>(i) / 3, second ? Color{0, 1, 0, 0.8F} : Color{1, 0, 0, 0.8F}};
    }
  }

  struct Case {
    std::string_view name;
    Draw a;
    Draw b;
    Draw inactive;
  };

  std::array<Case, 6> cases() {
    std::array<Case, 6> result{};
    {
      auto& c = result[0];
      c.name = "premultiplied material";
      c.a.tint = {1, 0, 0, 1};
      c.b.tint = {0, 1, 1, 0.5F};
      c.a.mono = true;
      c.b.mono = false;
      c.a.mask = false;
      c.b.mask = true;
      c.a.borderWidth = 1;
      c.b.borderWidth = 4;
      c.b.border = {0, 1, 0, 1};
      useScrim(c.a, false);
      useScrim(c.b, true);
      c.inactive = c.b;
      c.inactive.premult = true;
    }
    {
      auto& c = result[1];
      c.name = "alpha mask";
      c.a.mono = c.b.mono = true;
      c.b.mask = true;
      c.inactive = c.b;
      c.inactive.mono = false;
    }
    {
      auto& c = result[2];
      c.name = "border color";
      c.a.borderWidth = c.b.borderWidth = 5;
      c.b.border = {0, 1, 0, 1};
      c.inactive = c.b;
      c.inactive.borderWidth = 0;
    }
    {
      auto& c = result[3];
      c.name = "scrim";
      useScrim(c.a, false);
      useScrim(c.b, true);
      c.inactive = c.b;
      c.inactive.scrim.enabled = false;
    }
    {
      auto& c = result[4];
      c.name = "texture size";
      c.a.fit = c.b.fit = 1;
      c.b.texW = 4;
      c.b.texH = 8;
      c.inactive = c.b;
      c.inactive.fit = 0;
    }
    {
      auto& c = result[5];
      c.name = "fade axis";
      c.a.fade.stops = c.b.fade.stops = {0, 12, 25, 42};
      c.b.fade.horizontal = true;
      c.inactive = c.b;
      c.inactive.fade.stops = {};
    }
    return result;
  }

  void testGroups(Fixture& fixture) {
    for (const Case& c : cases()) {
      ImageProgram left, right, fresh;
      const Pixels a = fixture.draw(left, c.a);
      const Pixels b = fixture.draw(right, c.b);
      check(a != b, std::string(c.name) + ": active values must have different pixels");
      // Different histories must not affect an identical draw with the group inactive.
      check(fixture.draw(left, c.inactive) == fixture.draw(right, c.inactive), std::string(c.name) + ": inactive draw reads stale values");
      // A reactivated group matches a fresh program with no prior values.
      const Pixels active = fixture.draw(left, c.b);
      check(active == fixture.draw(fresh, c.b) && active == b, std::string(c.name) + ": stale reactivated values");
      glUseProgram(0);
      left.destroy();
      right.destroy();
      fresh.destroy();
    }
  }
} // namespace

int main() {
  try {
    ImageProgram surviving;
    const Draw material = cases()[0].b;
    Pixels expected;
    {
      Fixture fixture;
      testGroups(fixture);
      expected = fixture.draw(surviving, material);
      surviving.abandon();
    }
    {
      Fixture fixture;
      ImageProgram fresh;
      check(fixture.draw(surviving, material) == expected, "abandoned program after context recreation");
      check(fixture.draw(fresh, material) == expected, "fresh program after context recreation");
      glUseProgram(0);
      surviving.destroy();
      fresh.destroy();
      check(fixture.draw(surviving, material) == expected, "program relink");
      glUseProgram(0);
      surviving.destroy();
    }
    std::puts("image uniform cache: six inactive/active groups, context recreation and relink passed");
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "image uniform cache: %s\n", error.what());
    return 1;
  }
}
