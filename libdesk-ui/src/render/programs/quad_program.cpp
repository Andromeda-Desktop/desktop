#include "render/programs/quad_program.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace {
  thread_local std::uint64_t multiProofDraws=0;

  constexpr char kTexturedVertexSource[] = R"(
precision highp float;

attribute vec2 a_position;
attribute vec2 a_texcoord;
attribute vec4 a_color;
varying vec2 v_texcoord;
varying vec4 v_color;

void main() {
    v_texcoord = a_texcoord;
    v_color = a_color;
    gl_Position = vec4(a_position, 0.0, 1.0);
}
)";

  constexpr char kTexturedFragmentSource[] = R"(
precision highp float;

uniform sampler2D u_texture;
uniform float u_source; // QuadProgram::Source
varying vec2 v_texcoord;
varying vec4 v_color;

void main() {
    vec4 t = texture2D(u_texture, v_texcoord);
    if (u_source < 0.5) {
        gl_FragColor = v_color * t.a;
    } else if (u_source < 1.5) {
        gl_FragColor = t * v_color.a;
    } else {
        gl_FragColor = vec4(t.rgb * t.a, t.a) * v_color;
    }
}
)";

  constexpr char kMultiVertexSource[] = R"(
precision highp float;

attribute vec2 a_position;
attribute vec2 a_texcoord;
attribute vec4 a_color;
attribute float a_slot;
varying float v_slot;
varying vec2 v_texcoord;
varying vec4 v_color;

void main() {
    v_texcoord = a_texcoord;
    v_slot = a_slot;
    v_color = a_color;
    gl_Position = vec4(a_position, 0.0, 1.0);
}
)";
  constexpr char kMultiFragmentSource[] = R"(
precision highp float;

varying float v_slot;
uniform sampler2D u_texture0;
uniform sampler2D u_texture1;
uniform sampler2D u_texture2;
uniform sampler2D u_texture3;
uniform sampler2D u_texture4;
uniform sampler2D u_texture5;
uniform sampler2D u_texture6;
uniform sampler2D u_texture7;
uniform float u_source; // QuadProgram::Source
varying vec2 v_texcoord;
varying vec4 v_color;

void main() {
    vec4 t;
    if (v_slot < 0.5) { t = texture2D(u_texture0, v_texcoord); }
    else if (v_slot < 1.5) { t = texture2D(u_texture1, v_texcoord); }
    else if (v_slot < 2.5) { t = texture2D(u_texture2, v_texcoord); }
    else if (v_slot < 3.5) { t = texture2D(u_texture3, v_texcoord); }
    else if (v_slot < 4.5) { t = texture2D(u_texture4, v_texcoord); }
    else if (v_slot < 5.5) { t = texture2D(u_texture5, v_texcoord); }
    else if (v_slot < 6.5) { t = texture2D(u_texture6, v_texcoord); }
    else { t = texture2D(u_texture7, v_texcoord); }
    if (u_source < 0.5) {
        gl_FragColor = v_color * t.a;
    } else if (u_source < 1.5) {
        gl_FragColor = t * v_color.a;
    } else {
        gl_FragColor = vec4(t.rgb * t.a, t.a) * v_color;
    }
}
)";

  constexpr char kColorVertexSource[] = R"(
precision highp float;

attribute vec2 a_position;
attribute vec4 a_color;
varying vec4 v_color;

void main() {
    v_color = a_color;
    gl_Position = vec4(a_position, 0.0, 1.0);
}
)";

  constexpr char kColorFragmentSource[] = R"(
precision highp float;

varying vec4 v_color;

void main() {
    gl_FragColor = v_color;
}
)";

} // namespace

void QuadProgram::append(
    std::vector<float>& out, const ClipSpace& space, std::span<const float> positions, std::span<const float> texcoords,
    float opacity, const Color& tint
) {
  const float a = tint.a * opacity;
  const float r = tint.r * a;
  const float g = tint.g * a;
  const float b = tint.b * a;
  const std::size_t vertices = std::min(positions.size(), texcoords.size()) / 2;
  const std::size_t start = out.size();
  out.resize(start + vertices * kFloatsPerVertex);
  float* v = out.data() + start;
  for (std::size_t i = 0; i < vertices * 2; i += 2, v += kFloatsPerVertex) {
    v[0] = space.x(positions[i]);
    v[1] = space.y(positions[i + 1]);
    v[2] = texcoords[i];
    v[3] = texcoords[i + 1];
    v[4] = r;
    v[5] = g;
    v[6] = b;
    v[7] = a;
  }
}

void QuadProgram::draw(TextureId texture, const std::vector<float>& vertices, Source source) {
  const bool textured = source != Source::Color;
  if ((textured && texture == 0) || vertices.empty()) {
    return;
  }
  const bool clips = ShaderProgram::hasClips();
  Variant& variant = m_variants[(textured ? 2U : 0U) + (clips ? 1U : 0U)];
  if (!variant.program.isValid()) {
    variant.program.create(
        textured ? kTexturedVertexSource : kColorVertexSource,
        textured ? kTexturedFragmentSource : kColorFragmentSource,
        clips ? ShaderProgram::Clips::Cut : ShaderProgram::Clips::Ignore
    );
    const GLuint id = variant.program.id();
    variant.position = glGetAttribLocation(id, "a_position");
    variant.color = glGetAttribLocation(id, "a_color");
    if (textured) {
      variant.texCoord = glGetAttribLocation(id, "a_texcoord");
      variant.sampler = glGetUniformLocation(id, "u_texture");
      variant.source = glGetUniformLocation(id, "u_source");
    }
    if (variant.position < 0
        || variant.color < 0
        || (textured && (variant.texCoord < 0 || variant.sampler < 0 || variant.source < 0))) {
      throw std::runtime_error("failed to query quad shader locations");
    }
  }
  variant.program.use();
  constexpr auto stride = static_cast<GLsizei>(kFloatsPerVertex * sizeof(float));
  const auto position = static_cast<GLuint>(variant.position);
  const auto color = static_cast<GLuint>(variant.color);
  glVertexAttribPointer(position, 2, GL_FLOAT, GL_FALSE, stride, vertices.data());
  glEnableVertexAttribArray(position);
  glVertexAttribPointer(color, 4, GL_FLOAT, GL_FALSE, stride, vertices.data() + 4);
  glEnableVertexAttribArray(color);
  if (textured) {
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture.value()));
    glUniform1i(variant.sampler, 0);
    glUniform1f(variant.source, static_cast<float>(source));
    glVertexAttribPointer(static_cast<GLuint>(variant.texCoord), 2, GL_FLOAT, GL_FALSE, stride, vertices.data() + 2);
    glEnableVertexAttribArray(static_cast<GLuint>(variant.texCoord));
  }
  glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size() / kFloatsPerVertex));
  glDisableVertexAttribArray(position);
  glDisableVertexAttribArray(color);
  if (textured) {
    glDisableVertexAttribArray(static_cast<GLuint>(variant.texCoord));
  }
}

std::uint64_t textAtlasMultiProofDraws() noexcept { return multiProofDraws; }

bool QuadProgram::drawMulti(std::span<const TextureId> textures, const std::vector<float>& vertices, Source source) {
  if (m_multiFailed || ShaderProgram::hasClips() || textures.size() < 2 || textures.size() > 8
      || vertices.empty() || vertices.size() % 9 != 0 || source == Source::Color) {
    return false;
  }
  if (!m_multi.program.isValid()) {
    GLint units = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    if (units < 8) {
      m_multiFailed = true;
      return false;
    }
    try {
      m_multi.program.create(kMultiVertexSource, kMultiFragmentSource, ShaderProgram::Clips::Ignore);
      const GLuint id = m_multi.program.id();
      m_multi.position = glGetAttribLocation(id, "a_position");
      m_multi.texCoord = glGetAttribLocation(id, "a_texcoord");
      m_multi.color = glGetAttribLocation(id, "a_color");
      m_multiSlot = glGetAttribLocation(id, "a_slot");
      m_multi.source = glGetUniformLocation(id, "u_source");
      for (std::size_t i = 0; i < m_multiSamplers.size(); ++i) {
        const std::string name = "u_texture" + std::to_string(i);
        m_multiSamplers[i] = glGetUniformLocation(id, name.c_str());
      }
      if (m_multi.position < 0 || m_multi.texCoord < 0 || m_multi.color < 0 || m_multiSlot < 0
          || m_multi.source < 0 || std::ranges::any_of(m_multiSamplers, [](GLint l) { return l < 0; })) {
        m_multi.program.destroy();
        m_multiFailed = true;
        return false;
      }
    } catch (const std::runtime_error&) {
      m_multi.program.destroy();
      m_multiFailed = true;
      return false;
    }
  }
  m_multi.program.use();
  glUniform1f(m_multi.source, static_cast<float>(source));
  // Experimental correctness-first state restoration. Count this cost on the target GPU.
  std::array<GLint, 8> previous{};
  for (std::size_t i = 0; i < 8; ++i) {
    glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
    if (i > 0) {
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous[i]);
    }
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(textures[i < textures.size() ? i : 0].value()));
    glUniform1i(m_multiSamplers[i], static_cast<GLint>(i));
  }
  constexpr GLsizei stride = 9 * sizeof(float);
  const auto attr = [&](GLint index, GLint size, std::size_t offset) {
    glVertexAttribPointer(static_cast<GLuint>(index), size, GL_FLOAT, GL_FALSE, stride, vertices.data() + offset);
    glEnableVertexAttribArray(static_cast<GLuint>(index));
  };
  attr(m_multi.position, 2, 0);
  attr(m_multi.texCoord, 2, 2);
  attr(m_multi.color, 4, 4);
  attr(m_multiSlot, 1, 8);
  glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size() / 9));
  ++multiProofDraws;
  for (GLint i : {m_multi.position, m_multi.texCoord, m_multi.color, m_multiSlot}) {
    glDisableVertexAttribArray(static_cast<GLuint>(i));
  }
  for (std::size_t i = 1; i < 8; ++i) {
    glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous[i]));
  }
  // Existing quad draws leave active unit zero. Leave its binding to the last original batch.
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(textures[static_cast<std::size_t>(vertices.back())].value()));
  return true;
}

void QuadProgram::destroy() {
  m_multi = {};
  m_multiFailed = false;
  for (Variant& variant : m_variants) {
    variant = {};
  }
}

void QuadProgram::abandon() noexcept {
  m_multi.program.abandon();
  m_multiFailed = false;
  for (Variant& variant : m_variants) {
    variant.program.abandon();
  }
}
