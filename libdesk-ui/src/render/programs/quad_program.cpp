#include "render/programs/quad_program.h"

#include <algorithm>
#include <stdexcept>

namespace {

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
    std::vector<float>& out, float surfaceWidth, float surfaceHeight, std::span<const float> positions,
    std::span<const float> texcoords, float opacity, const Color& tint
) {
  const float a = tint.a * opacity;
  const float r = tint.r * a;
  const float g = tint.g * a;
  const float b = tint.b * a;
  const std::size_t vertices = std::min(positions.size(), texcoords.size()) / 2;
  const std::size_t start = out.size();
  out.resize(start + vertices * kFloatsPerVertex);
  const float sx = 2.0F / surfaceWidth;
  const float sy = 2.0F / surfaceHeight;
  float* v = out.data() + start;
  for (std::size_t i = 0; i < vertices * 2; i += 2, v += kFloatsPerVertex) {
    v[0] = positions[i] * sx - 1.0F;
    v[1] = 1.0F - positions[i + 1] * sy;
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

void QuadProgram::destroy() {
  for (Variant& variant : m_variants) {
    variant = {};
  }
}

void QuadProgram::abandon() noexcept {
  for (Variant& variant : m_variants) {
    variant.program.abandon();
  }
}
