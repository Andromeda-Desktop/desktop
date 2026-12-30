#include "render/programs/live_scene_program.h"

#include "core/log.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <stdexcept>

namespace {

  constexpr Logger kLog("live-scene");

  constexpr const char* kPictureVertex = R"(
precision highp float;
attribute vec2 a_position;
uniform vec2 u_surface;
uniform mat3 u_transform;
uniform vec4 u_box;
varying vec2 v_texcoord;
void main() {
  v_texcoord = a_position;
  vec2 p = (u_transform * vec3(mix(u_box.xy, u_box.zw, a_position), 1.0)).xy / u_surface;
  gl_Position = vec4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
}
)";

  constexpr const char* kPictureFragment = R"(
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
uniform sampler2D u_texture;
uniform float u_opacity;
varying vec2 v_texcoord;
void main() {
  gl_FragColor = texture2D(u_texture, v_texcoord) * u_opacity;
}
)";

  // The line is drawn half a pixel wider on each side and fades over the last pixel. One thinner than a pixel is drawn
  // a pixel wide and paler, so it does not break up.
  constexpr const char* kLineVertex = R"(
precision highp float;
attribute vec2 a_point;
attribute vec2 a_normal;
attribute float a_side;
attribute vec4 a_color;
uniform vec2 u_surface;
uniform mat3 u_transform;
uniform float u_scale;
varying vec4 v_color;
varying float v_across;
varying float v_half;
void main() {
  vec2 p = (u_transform * vec3(a_point, 1.0)).xy;
  vec2 along = (u_transform * vec3(a_normal.y, -a_normal.x, 0.0)).xy;
  vec2 n = (u_transform * vec3(a_normal, 0.0)).xy;
  // What the width measures square to the line once the transform has slanted it.
  vec2 square = vec2(-along.y, along.x) / max(length(along), 1e-6);
  float reach = dot(n, square);
  float half_width = max(abs(reach) * u_scale, 1e-4);
  float shown = max(half_width, 0.5);
  v_color = a_color * min(half_width / 0.5, 1.0);
  v_half = shown;
  v_across = a_side * (shown + 0.5);
  p += square * (reach < 0.0 ? -1.0 : 1.0) * (shown + 0.5) / u_scale;
  p /= u_surface;
  gl_Position = vec4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
}
)";

  constexpr const char* kLineFragment = R"(
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
uniform float u_opacity;
varying vec4 v_color;
varying float v_across;
varying float v_half;
void main() {
  gl_FragColor = v_color * (clamp(v_half + 0.5 - abs(v_across), 0.0, 1.0) * u_opacity);
}
)";

  constexpr std::array<GLfloat, 8> kQuad = {0, 0, 1, 0, 0, 1, 1, 1};

  const void* offset(std::size_t bytes) { return reinterpret_cast<const void*>(bytes); }

} // namespace

bool LiveSceneProgram::ensurePrograms() {
  if (m_tried) {
    return m_picture.isValid() && m_line.isValid();
  }
  m_tried = true;
  try {
    m_picture.create(kPictureVertex, kPictureFragment);
    m_line.create(kLineVertex, kLineFragment);
  } catch (const std::runtime_error& error) {
    kLog.warn("{}", error.what());
    m_picture.destroy();
    m_line.destroy();
    return false;
  }
  GLuint id = m_picture.id();
  m_pu = {glGetAttribLocation(id, "a_position"), glGetUniformLocation(id, "u_surface"),
          glGetUniformLocation(id, "u_transform"), glGetUniformLocation(id, "u_box"),
          glGetUniformLocation(id, "u_texture"), glGetUniformLocation(id, "u_opacity")};
  id = m_line.id();
  m_lu = {glGetAttribLocation(id, "a_point"), glGetAttribLocation(id, "a_normal"), glGetAttribLocation(id, "a_side"),
          glGetAttribLocation(id, "a_color"), glGetUniformLocation(id, "u_surface"),
          glGetUniformLocation(id, "u_transform"), glGetUniformLocation(id, "u_scale"),
          glGetUniformLocation(id, "u_opacity")};
  return true;
}

const LiveSceneProgram::Loaded& LiveSceneProgram::loaded(const std::shared_ptr<const live::Scene>& scene) {
  if (const auto it = std::ranges::find(m_loaded, scene->id, &Loaded::id); it != m_loaded.end()) {
    return *it;
  }
  // Scenes that nobody holds any more leave when a new one comes.
  std::erase_if(m_loaded, [](Loaded& old) {
    if (!old.scene.expired()) {
      return false;
    }
    release(old);
    return true;
  });

  Loaded fresh{.scene = scene, .id = scene->id};
  std::size_t vertices = 0;
  glActiveTexture(GL_TEXTURE0);
  for (const live::Part& part : scene->parts) {
    GLuint texture = 0;
    vertices += part.lines.size();
    if (!part.pixels.empty()) {
      glGenTextures(1, &texture);
      glBindTexture(GL_TEXTURE_2D, texture);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      glTexImage2D(
          GL_TEXTURE_2D, 0, GL_RGBA, part.width, part.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, part.pixels.data()
      );
      std::vector<std::uint8_t>().swap(part.pixels);
    }
    fresh.textures.push_back(texture);
  }
  if (vertices > 0) {
    glGenBuffers(1, &fresh.lines);
    glBindBuffer(GL_ARRAY_BUFFER, fresh.lines);
    glBufferData(
        GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices * sizeof(live::Vertex)), nullptr, GL_STATIC_DRAW
    );
    std::size_t at = 0;
    for (const live::Part& part : scene->parts) {
      if (!part.lines.empty()) {
        const std::size_t size = part.lines.size() * sizeof(live::Vertex);
        glBufferSubData(
            GL_ARRAY_BUFFER, static_cast<GLintptr>(at), static_cast<GLsizeiptr>(size), part.lines.data()
        );
        at += size;
      }
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
  }
  m_loaded.push_back(std::move(fresh));
  return m_loaded.back();
}

void LiveSceneProgram::draw(const LiveSceneDraw& d) {
  if (d.scene == nullptr || d.surfaceWidth <= 0.0F || d.surfaceHeight <= 0.0F || !ensurePrograms()) {
    return;
  }
  const Loaded& gpu = loaded(d.scene);
  const float opacity = std::clamp(d.opacity, 0.0F, 1.0F);
  enum class Bound : std::uint8_t { None, Picture, Line };
  Bound bound = Bound::None;
  const auto leave = [&] {
    if (bound == Bound::Picture) {
      glDisableVertexAttribArray(static_cast<GLuint>(m_pu.position));
    } else if (bound == Bound::Line) {
      for (const GLint attribute : {m_lu.point, m_lu.normal, m_lu.side, m_lu.color}) {
        glDisableVertexAttribArray(static_cast<GLuint>(attribute));
      }
      glBindBuffer(GL_ARRAY_BUFFER, 0);
    }
    bound = Bound::None;
  };

  GLint first = 0;
  for (std::size_t i = 0; i < d.scene->parts.size(); ++i) {
    const live::Part& part = d.scene->parts[i];
    const auto count = static_cast<GLsizei>(part.lines.size());
    const GLint start = first;
    first += count;
    const float alpha = part.alpha(d.seconds) * opacity;
    if (alpha <= 0.0F) {
      continue;
    }
    const Mat3 transform = d.transform * part.transform(d.seconds);
    if (count > 0) {
      if (bound != Bound::Line) {
        leave();
        bound = Bound::Line;
        m_line.use();
        glUniform2f(m_lu.surface, d.surfaceWidth, d.surfaceHeight);
        glUniform1f(m_lu.scale, d.scale);
        glBindBuffer(GL_ARRAY_BUFFER, gpu.lines);
        constexpr auto kStride = static_cast<GLsizei>(sizeof(live::Vertex));
        const auto attribute = [&](GLint location, GLint size, GLenum type, GLboolean normalized, std::size_t at) {
          glVertexAttribPointer(static_cast<GLuint>(location), size, type, normalized, kStride, offset(at));
          glEnableVertexAttribArray(static_cast<GLuint>(location));
        };
        attribute(m_lu.point, 2, GL_FLOAT, GL_FALSE, offsetof(live::Vertex, x));
        attribute(m_lu.normal, 2, GL_FLOAT, GL_FALSE, offsetof(live::Vertex, nx));
        attribute(m_lu.side, 1, GL_FLOAT, GL_FALSE, offsetof(live::Vertex, side));
        attribute(m_lu.color, 4, GL_UNSIGNED_BYTE, GL_TRUE, offsetof(live::Vertex, color));
      }
      glUniformMatrix3fv(m_lu.transform, 1, GL_FALSE, transform.m.data());
      glUniform1f(m_lu.opacity, alpha);
      glDrawArrays(GL_TRIANGLE_STRIP, start, count);
      continue;
    }
    if (gpu.textures[i] == 0) {
      continue;
    }
    if (bound != Bound::Picture) {
      leave();
      bound = Bound::Picture;
      m_picture.use();
      glUniform2f(m_pu.surface, d.surfaceWidth, d.surfaceHeight);
      glUniform1i(m_pu.texture, 0);
      glActiveTexture(GL_TEXTURE0);
      glBindBuffer(GL_ARRAY_BUFFER, 0);
      glVertexAttribPointer(static_cast<GLuint>(m_pu.position), 2, GL_FLOAT, GL_FALSE, 0, kQuad.data());
      glEnableVertexAttribArray(static_cast<GLuint>(m_pu.position));
    }
    glBindTexture(GL_TEXTURE_2D, gpu.textures[i]);
    glUniformMatrix3fv(m_pu.transform, 1, GL_FALSE, transform.m.data());
    glUniform4f(m_pu.box, part.bounds.x0, part.bounds.y0, part.bounds.x1, part.bounds.y1);
    glUniform1f(m_pu.opacity, alpha);
    // What covers all needs no mixing.
    const bool solid = part.opaque && alpha >= 1.0F && !ShaderProgram::hasClips();
    if (solid) {
      glDisable(GL_BLEND);
    }
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (solid) {
      glEnable(GL_BLEND);
    }
  }
  leave();
}

void LiveSceneProgram::release(Loaded& loaded) {
  for (const GLuint texture : loaded.textures) {
    if (texture != 0) {
      glDeleteTextures(1, &texture);
    }
  }
  if (loaded.lines != 0) {
    glDeleteBuffers(1, &loaded.lines);
  }
  loaded = {};
}

void LiveSceneProgram::destroy() {
  for (Loaded& loaded : m_loaded) {
    release(loaded);
  }
  m_loaded.clear();
  m_picture.destroy();
  m_line.destroy();
  m_tried = false;
}

void LiveSceneProgram::abandon() noexcept {
  m_loaded.clear();
  m_picture.abandon();
  m_line.abandon();
  m_tried = false;
}
