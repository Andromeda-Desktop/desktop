#include "render/backend/gles_picture_reader.h"

#include "core/log.h"
#include "render/core/texture_manager.h"

#include <GLES3/gl3.h>
#include <array>
#include <stdexcept>
#include <unistd.h>
#include <utility>

namespace {

  constexpr Logger kLog("render");

  constexpr const char* kVertex = R"(
attribute vec2 a_position;
attribute vec2 a_texcoord;
varying vec2 v_texcoord;
void main() {
  v_texcoord = a_texcoord;
  gl_Position = vec4(a_position, 0.0, 1.0);
}
)";

  // The same conversion as picture::composeCpu().
  constexpr const char* kFragment = R"(
precision highp float;
uniform highp sampler2D u_texture;
uniform int u_alpha;
uniform int u_pq;
uniform float u_sdr_white;
uniform int u_gamma22;
varying vec2 v_texcoord;

float nits(float code) {
  float root = pow(code, 1.0 / 78.84375);
  return pow(max(root - 0.8359375, 0.0) / (18.8515625 - 18.6875 * root), 1.0 / 0.1593017578125) * 10000.0;
}

float encode(float linear) {
  float value = clamp(linear, 0.0, 1.0);
  if (u_gamma22 == 1) {
    return pow(value, 1.0 / 2.2);
  }
  return value <= 0.0031308 ? 12.92 * value : 1.055 * pow(value, 1.0 / 2.4) - 0.055;
}

void main() {
  vec4 colour = texture2D(u_texture, v_texcoord);
  if (u_alpha == 0) {
    colour.a = 1.0;
  } else if (u_alpha == 2) {
    colour.rgb *= colour.a;
  }
  if (u_pq == 1) {
    vec3 light = vec3(nits(colour.r), nits(colour.g), nits(colour.b)) / u_sdr_white;
    colour.rgb = vec3(
        encode(dot(light, vec3(1.6605, -0.5876, -0.0728))), encode(dot(light, vec3(-0.1246, 1.1329, -0.0083))),
        encode(dot(light, vec3(-0.0182, -0.1006, 1.1187)))
    );
  }
  gl_FragColor = colour;
}
)";

  class GlesPictureRead final : public RenderPictureRead {
  public:
    GlesPictureRead(RenderBackend& backend, GLuint buffer, std::size_t size, int fence)
        : m_backend(backend), m_generation(backend.textureManager().generation()), m_buffer(buffer), m_size(size),
          m_fence(fence) {}

    ~GlesPictureRead() override {
      if (m_fence >= 0) {
        ::close(m_fence);
      }
      // After a graphics reset the name is gone, and may be another buffer's.
      if (m_generation != m_backend.textureManager().generation() || !m_backend.makeCurrentNoSurface()) {
        return;
      }
      if (m_mapped) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, m_buffer);
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      }
      glDeleteBuffers(1, &m_buffer);
    }

    GlesPictureRead(const GlesPictureRead&) = delete;
    GlesPictureRead& operator=(const GlesPictureRead&) = delete;

    [[nodiscard]] int takeFence() override { return std::exchange(m_fence, -1); }

    [[nodiscard]] std::span<const std::uint8_t> map() override {
      if (m_generation != m_backend.textureManager().generation() || !m_backend.makeCurrentNoSurface()) {
        return {};
      }
      glBindBuffer(GL_PIXEL_PACK_BUFFER, m_buffer);
      const void* pixels =
          glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, static_cast<GLsizeiptr>(m_size), GL_MAP_READ_BIT);
      glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      if (pixels == nullptr) {
        return {};
      }
      m_mapped = true;
      return {static_cast<const std::uint8_t*>(pixels), m_size};
    }

  private:
    RenderBackend& m_backend;
    std::uint64_t m_generation;
    GLuint m_buffer;
    std::size_t m_size;
    int m_fence;
    bool m_mapped = false;
  };

  void drawLayer(GLuint program, const picture::Layout& layout, const picture::Layer& layer, const picture::Source& source) {
    const picture::Box& part = layer.part;
    const picture::Box& target = layer.target;
    const auto uprightWidth = static_cast<double>(source.uprightWidth());
    const auto uprightHeight = static_cast<double>(source.uprightHeight());
    std::array<GLfloat, 12> positions{};
    std::array<GLfloat, 12> texcoords{};
    constexpr std::array<std::array<int, 2>, 6> kCorners{{{0, 0}, {1, 0}, {0, 1}, {0, 1}, {1, 0}, {1, 1}}};
    for (std::size_t i = 0; i < kCorners.size(); ++i) {
      const auto [right, bottom] = kCorners[i];
      // Row 0 of the framebuffer is the picture's top row, so the pixels read back in order.
      positions[i * 2] = static_cast<GLfloat>(2.0 * (target.x + right * target.width) / layout.width - 1.0);
      positions[i * 2 + 1] = static_cast<GLfloat>(2.0 * (target.y + bottom * target.height) / layout.height - 1.0);
      const auto at = picture::bufferPosition(
          source.transform, (part.x + right * part.width) / uprightWidth,
          (part.y + bottom * part.height) / uprightHeight
      );
      texcoords[i * 2] = static_cast<GLfloat>(at[0]);
      texcoords[i * 2 + 1] = static_cast<GLfloat>(at[1]);
    }

    const GLint filter = part.width == target.width && part.height == target.height ? GL_NEAREST : GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    if (source.alpha == picture::Alpha::Opaque) {
      glDisable(GL_BLEND);
    } else {
      glEnable(GL_BLEND);
      glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    glUniform1i(glGetUniformLocation(program, "u_alpha"), static_cast<GLint>(source.alpha));
    glUniform1i(glGetUniformLocation(program, "u_pq"), source.encoding == picture::Encoding::Pq ? 1 : 0);
    glUniform1f(glGetUniformLocation(program, "u_sdr_white"), source.sdrWhite);
    glUniform1i(glGetUniformLocation(program, "u_gamma22"), source.sdrCurve == picture::SdrCurve::Gamma22 ? 1 : 0);
    const auto position = static_cast<GLuint>(glGetAttribLocation(program, "a_position"));
    const auto texcoord = static_cast<GLuint>(glGetAttribLocation(program, "a_texcoord"));
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(position, 2, GL_FLOAT, GL_FALSE, 0, positions.data());
    glVertexAttribPointer(texcoord, 2, GL_FLOAT, GL_FALSE, 0, texcoords.data());
    glEnableVertexAttribArray(position);
    glEnableVertexAttribArray(texcoord);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisableVertexAttribArray(position);
    glDisableVertexAttribArray(texcoord);
  }

} // namespace

bool GlesPictureReader::prepare() {
  if (!m_program.isValid()) {
    try {
      m_program.create(kVertex, kFragment);
    } catch (const std::runtime_error& error) {
      kLog.warn("{}", error.what());
      return false;
    }
  }
  return true;
}

std::unique_ptr<RenderPictureRead> GlesPictureReader::read(
    const picture::Layout& layout, std::span<const picture::Source> sources, std::span<const TextureId> textures
) {
  if (!prepare()) {
    return nullptr;
  }
  // Old errors leave one per call; after a graphics reset some drivers report the lost context on every call.
  for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {
  }

  GLuint colour = 0;
  GLuint framebuffer = 0;
  glGenTextures(1, &colour);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, colour);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, layout.width, layout.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colour, 0);

  GLuint buffer = 0;
  const std::size_t size = static_cast<std::size_t>(layout.width) * static_cast<std::size_t>(layout.height) * 4U;
  bool drawn = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  if (drawn) {
    glViewport(0, 0, layout.width, layout.height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_DITHER);
    glClearColor(0.0F, 0.0F, 0.0F, 0.0F);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(m_program.id());
    glUniform1i(glGetUniformLocation(m_program.id(), "u_texture"), 0);
    for (const picture::Layer& layer : layout.layers) {
      glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(textures[layer.source].value()));
      drawLayer(m_program.id(), layout, layer, sources[layer.source]);
    }
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
    glBufferData(GL_PIXEL_PACK_BUFFER, static_cast<GLsizeiptr>(size), nullptr, GL_STREAM_READ);
    glReadPixels(0, 0, layout.width, layout.height, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glEnable(GL_DITHER);
    glUseProgram(0);
    drawn = glGetError() == GL_NO_ERROR;
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &framebuffer);
  glDeleteTextures(1, &colour);
  if (!drawn) {
    kLog.warn("picture read back of {}x{} failed", layout.width, layout.height);
    glDeleteBuffers(1, &buffer);
    return nullptr;
  }
  return std::make_unique<GlesPictureRead>(m_backend, buffer, size, m_backend.textureManager().submittedWorkFence());
}
