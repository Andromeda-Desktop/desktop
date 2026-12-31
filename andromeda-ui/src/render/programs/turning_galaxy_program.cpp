#include "render/programs/turning_galaxy_program.h"

#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <string>

namespace {

  constexpr Logger kLog("live-galaxy");

  // The disc of a galaxy that leans away from us, in the 3840 x 2160 of the drawing. CO is its core, TH how far it is
  // tilted on the screen, A and B half its axes, Q how strongly the far side shrinks.
  constexpr const char* kShare = R"(
precision highp float;
uniform float u_time;
uniform vec2 u_size;      // px
uniform sampler2D u_base, u_light, u_turn;
uniform mat3 u_place;     // from the surface, 0 to 1 down, to clip space
uniform float u_opacity;
const vec2 SRC = vec2(3840.0, 2160.0), CO = vec2(1919.5, 973.0);
const float TH = 0.42704, A = 1377.98, B = 362.21, Q = 0.35485;
const float SPIN = 0.0349066;   // radians a second: once round in three minutes
// The nearest rate that comes round in six hours.
float rate(float w) { return floor(w * 3437.7468 + 0.5) * 2.9088821e-4; }
float grown() { return max(u_size.x / SRC.x, u_size.y / SRC.y); }
vec2 view() {
  return vec2(sin(u_time * rate(0.071)) + 0.5 * sin(u_time * rate(0.113) + 1.0), 0.7 * sin(u_time * rate(0.089) + 2.0)) * 7.0;
}
vec2 along() { return vec2(cos(TH), sin(TH)); }
vec2 away() { return vec2(sin(TH), -cos(TH)); }
mat2 turned(float a) { return mat2(cos(a), sin(a), -sin(a), cos(a)); }
vec3 lit(vec3 c) { return c * c * c; }   // the maps keep the cube root of the light
vec3 shown(vec3 c) {
  c = max(c, 0.0);
  c = mix(c, 0.8 + 0.2 * (1.0 - exp((0.8 - c) / 0.2)), step(0.8, c));
  return mix(c * 12.92, 1.055 * pow(max(c, vec3(1e-6)), vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c));
}
)";

  constexpr const char* kDiscVertex = R"(
attribute vec2 a_at;   // 0 to 1, down
varying vec2 v_at;     // on the drawing
void main() {
  v_at = SRC * 0.5 + (a_at - 0.5) * u_size / grown();
  gl_Position = vec4((u_place * vec3(a_at, 1.0)).xy, 0.0, 1.0);
}
)";

  constexpr const char* kDiscFragment = R"(
varying vec2 v_at;
void main() {
  vec2 q = v_at + view() * 0.35, d = q - CO;
  vec3 c = lit(texture2D(u_base, q / SRC).rgb);
  vec4 light = texture2D(u_light, q / SRC);
  vec3 e = lit(light.rgb);
  float lum = dot(e, vec3(0.33));
  e = max(mix(vec3(lum), e, 1.17), 0.0);
  float a = dot(d, along()), b = dot(d, away()), k = B + Q * b;
  if (k > 25.0) {
    vec2 p = vec2(a * (1.0 - Q * b / k) / A, b / k);   // seen from above
    float r = length(p);
    vec3 g = texture2D(u_turn, turned(-u_time * SPIN) * p * vec2(1.0, -1.0) / 3.24 + 0.5).rgb;
    float dust = clamp(max(light.a * 1.456, 0.30), 0.0, 1.35) * smoothstep(0.07, 0.26, r) * (1.0 - smoothstep(1.05, 1.42, r));
    // The young outer disc is bluer and brighter than its old light.
    e *= mix(vec3(1.0), vec3(0.90, 1.21, 1.72), smoothstep(0.52, 0.95, r) * 0.8);
    vec3 through = exp(-vec3(0.80, 1.05, 1.32) * (g.r - 0.4384) * 4.0 * dust);
    e *= through * 1.12;
    float young = smoothstep(0.34, 0.72, r) * (1.0 - smoothstep(1.0, 1.46, r));
    e += vec3(0.05, 0.235, 1.0) * (g.g * g.g * 2.9 + g.g * 0.15) * young * min(lum * 22.0, 1.0) * (0.040 + lum * 0.55)
        * mix(1.0, through.g, 0.5);
    e += vec3(0.05, 0.014, 0.021) * g.b * young;
  }
  c = (c + e) * (1.0 + exp(-dot(d, d) / 18050.0) * 0.05 * sin(u_time * rate(0.37)));
  float grain = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5;
  gl_FragColor = vec4(shown(c) + grain / 255.0, 1.0) * u_opacity;
}
)";

  constexpr const char* kStarVertex = R"(
attribute vec2 a_at;
attribute vec4 a_kind;   // size, kind, two lucky numbers
attribute vec3 a_color;
varying vec3 v_color, v_behind;
varying float v_radius;
void main() {
  float a = a_kind.z, b = a_kind.w, size = a_kind.x * 4.0, twinkle, bright = 1.0;
  vec3 c = lit(a_color);
  vec2 at, v = view();
  if (a_kind.y < 0.25) {
    // It goes round, the nearer to the core the faster, a little above or below the disc.
    vec2 p = a_at * 1.5;
    float r = length(p);
    p = turned(u_time * rate(SPIN * 1.06 * min(pow(0.95 / max(r, 0.16), 0.85), 3.2))) * p;
    float high = (a - 0.5) * (a - 0.5) * (b > 0.5 ? 1.0 : -1.0) * 0.10 * (1.0 - 0.4 * r), w = 1.0 - Q * p.y;
    if (w < 0.12) {
      gl_Position = vec4(3.0, 3.0, 0.0, 1.0);
      gl_PointSize = 1.0;
      return;
    }
    at = CO + along() * A * p.x / w + away() * (B * p.y + high * A * 0.93) / w - v * (0.35 + high * 9.0 + 0.25 * (1.0 / w - 1.0));
    size /= w;
    // The arms pass through the stars and light them up.
    vec3 g = texture2DLod(u_turn, turned(-u_time * SPIN) * p * vec2(1.0, -1.0) / 3.24 + 0.5, 2.0).rgb;
    float arms = smoothstep(0.2, 0.5, r);
    bright = mix(0.8, 0.62 + 2.6 * g.g + 0.5 * (0.5 - g.r), arms);
    c = mix(c, max(max(c.r, c.g), c.b) * vec3(0.30, 0.52, 1.15), smoothstep(0.25, 0.7, g.g) * arms * 0.75);
    twinkle = 1.0 + (a > 0.72 ? 0.55 : 0.12) * sin(u_time * rate(0.7 + 2.1 * b) + a * 60.0);
  } else {
    bool companion = a_kind.y > 0.75;
    at = SRC * 0.5 * (1.0 + a_at) - v * (companion ? 0.2 : mix(0.05, 0.9, smoothstep(0.05, 0.8, length(c)) * b));
    twinkle = 1.0 + (companion ? 0.15 : 0.35) * sin(u_time * rate(0.5 + 1.7 * b) + a * 60.0);
  }
  vec2 there = (at + v * 0.35) / SRC;
  v_behind = shown(lit(texture2DLod(u_base, there, 0.0).rgb) + lit(texture2DLod(u_light, there, 0.0).rgb) * 0.9);
  size = min(size, 2.6) * grown();
  float seen = min(size / 0.62, 1.0);   // smaller than a pixel: as large as one, but fainter
  v_radius = max(size, 0.62);
  v_color = c * seen * seen * max(twinkle, 0.0) * bright;
  gl_Position = vec4((u_place * vec3((at - SRC * 0.5) * grown() / u_size + 0.5, 1.0)).xy, 0.0, 1.0);
  gl_PointSize = ceil(v_radius * 5.0 + 2.0);
}
)";

  // Light adds up as light, and the target keeps colours: what the star adds follows from what is behind it.
  constexpr const char* kStarFragment = R"(
varying vec3 v_color, v_behind;
varying float v_radius;
void main() {
  vec2 d = (gl_PointCoord - 0.5) * ceil(v_radius * 5.0 + 2.0);
  vec3 b = mix(v_behind / 12.92, pow((v_behind + 0.055) / 1.055, vec3(2.4)), step(0.04045, v_behind));
  vec3 c = shown(b + v_color * exp(-dot(d, d) / (2.0 * v_radius * v_radius)));
  gl_FragColor = vec4(max(c - v_behind, 0.0) / (1.0 - v_behind * 0.98), 0.0) * u_opacity;
}
)";

  constexpr const char* kMeteorVertex = R"(
attribute vec2 a_at;
uniform vec4 u_path;   // tail, head
varying vec2 v_on;
void main() {
  v_on = a_at;
  vec2 along = normalize(u_path.zw - u_path.xy);
  vec2 at = mix(u_path.xy, u_path.zw, a_at.x) + vec2(-along.y, along.x) * (a_at.y * 2.0 - 1.0) * 3.2;
  gl_Position = vec4((u_place * vec3((at - SRC * 0.5) * grown() / u_size + 0.5, 1.0)).xy, 0.0, 1.0);
}
)";

  constexpr const char* kMeteorFragment = R"(
varying vec2 v_on;
uniform float u_bright;
void main() {
  float y = abs(v_on.y - 0.5) * 2.0;
  gl_FragColor = vec4(shown(vec3(0.85, 0.93, 1.0) * u_bright * pow(v_on.x, 2.6) * exp(-y * y * 7.0)), 0.0) * u_opacity;
}
)";

  constexpr std::array<GLfloat, 8> kQuad = {0, 0, 1, 0, 0, 1, 1, 1};

  const void* offset(std::size_t bytes) { return reinterpret_cast<const void*>(bytes); }

} // namespace

void TurningGalaxyProgram::Stage::create(const char* vertex, const char* fragment) {
  const std::string from = std::string(kShare) + vertex;
  const std::string to = std::string(kShare) + fragment;
  program.create(from.c_str(), to.c_str());
  const GLuint id = program.id();
  time = glGetUniformLocation(id, "u_time");
  size = glGetUniformLocation(id, "u_size");
  place = glGetUniformLocation(id, "u_place");
  opacity = glGetUniformLocation(id, "u_opacity");
  path = glGetUniformLocation(id, "u_path");
  light = glGetUniformLocation(id, "u_bright");
  samplers = {
      glGetUniformLocation(id, "u_base"), glGetUniformLocation(id, "u_light"), glGetUniformLocation(id, "u_turn")
  };
  attributes = {glGetAttribLocation(id, "a_at"), glGetAttribLocation(id, "a_kind"), glGetAttribLocation(id, "a_color")};
}

bool TurningGalaxyProgram::ensurePrograms() {
  if (m_tried) {
    return m_disc.program.isValid();
  }
  m_tried = true;
  // Its maps are of any size and read at smaller sizes too, also where the stars are placed.
  const auto* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  if (version == nullptr || std::strstr(version, "OpenGL ES 2") != nullptr) {
    kLog.info("stands still: the graphics driver has no OpenGL ES 3");
    return false;
  }
  try {
    m_disc.create(kDiscVertex, kDiscFragment);
    m_star.create(kStarVertex, kStarFragment);
    m_meteor.create(kMeteorVertex, kMeteorFragment);
  } catch (const std::runtime_error& error) {
    kLog.warn("{}", error.what());
    m_disc.program.destroy();
    m_star.program.destroy();
    m_meteor.program.destroy();
    return false;
  }
  return true;
}

const TurningGalaxyProgram::Loaded&
TurningGalaxyProgram::loaded(const std::shared_ptr<const live::TurningGalaxy>& art) {
  if (const auto it = std::ranges::find(m_loaded, art->id(), &Loaded::id); it != m_loaded.end()) {
    return *it;
  }
  // Those that nobody holds any more leave when a new one comes.
  std::erase_if(m_loaded, [](Loaded& old) {
    if (!old.art.expired()) {
      return false;
    }
    glDeleteTextures(static_cast<GLsizei>(old.textures.size()), old.textures.data());
    glDeleteBuffers(1, &old.stars);
    return true;
  });
  Loaded fresh{.art = art, .id = art->id()};
  glGenTextures(static_cast<GLsizei>(fresh.textures.size()), fresh.textures.data());
  glActiveTexture(GL_TEXTURE0);
  std::size_t bytes = 0;
  for (std::size_t i = 0; i < fresh.textures.size(); ++i) {
    live::Pixels& layer = art->layers()[i];
    glBindTexture(GL_TEXTURE_2D, fresh.textures[i]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, layer.width, layer.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, layer.rgba.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    bytes += layer.rgba.size() * 4 / 3;
    std::vector<std::uint8_t>().swap(layer.rgba);
  }
  std::vector<live::TurningGalaxy::Star>& stars = art->stars();
  glGenBuffers(1, &fresh.stars);
  glBindBuffer(GL_ARRAY_BUFFER, fresh.stars);
  glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(stars.size() * sizeof(stars[0])), stars.data(), GL_STATIC_DRAW);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  fresh.count = static_cast<GLsizei>(stars.size());
  bytes += stars.size() * sizeof(stars[0]);
  std::vector<live::TurningGalaxy::Star>().swap(stars);
  kLog.info("{} stars on the GPU: {} MiB", fresh.count, (bytes + 524288) / 1048576);
  m_loaded.push_back(std::move(fresh));
  return m_loaded.back();
}

void TurningGalaxyProgram::draw(const LiveArtDraw& d) {
  const auto art = std::static_pointer_cast<const live::TurningGalaxy>(d.art);
  if (art == nullptr || d.surfaceWidth <= 0.0F || d.surfaceHeight <= 0.0F || !ensurePrograms()) {
    return;
  }
  const float opacity = std::clamp(d.opacity, 0.0F, 1.0F);
  const auto width = std::round(d.width * d.scale);
  const auto height = std::round(d.height * d.scale);
  if (width < 1.0F || height < 1.0F || opacity <= 0.0F) {
    return;
  }
  const Loaded& gpu = loaded(art);
  const Mat3 place = Mat3::translation(-1.0F, 1.0F)
      * Mat3::scale(2.0F / d.surfaceWidth, -2.0F / d.surfaceHeight)
      * d.transform
      * Mat3::scale(d.width, d.height);
  for (std::size_t i = 0; i < gpu.textures.size(); ++i) {
    glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + i));
    glBindTexture(GL_TEXTURE_2D, gpu.textures[i]);
  }
  const auto share = [&](const Stage& stage) {
    stage.program.use();
    for (std::size_t i = 0; i < stage.samplers.size(); ++i) {
      glUniform1i(stage.samplers[i], static_cast<GLint>(i));
    }
    glUniform1f(stage.time, static_cast<float>(art->seconds()));
    glUniform2f(stage.size, width, height);
    glUniformMatrix3fv(stage.place, 1, GL_FALSE, place.m.data());
    glUniform1f(stage.opacity, opacity);
  };
  const auto quad = [](const Stage& stage) {
    const auto at = static_cast<GLuint>(stage.attributes[At]);
    glVertexAttribPointer(at, 2, GL_FLOAT, GL_FALSE, 0, kQuad.data());
    glEnableVertexAttribArray(at);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisableVertexAttribArray(at);
  };

  glBindBuffer(GL_ARRAY_BUFFER, 0);
  share(m_disc);
  // What covers all needs no mixing.
  const bool solid = opacity >= 1.0F && !ShaderProgram::hasClips();
  if (solid) {
    glDisable(GL_BLEND);
  }
  quad(m_disc);
  if (solid) {
    glEnable(GL_BLEND);
  }

  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_COLOR);
  share(m_star);
  glBindBuffer(GL_ARRAY_BUFFER, gpu.stars);
  using Star = live::TurningGalaxy::Star;
  const auto attribute = [this](Attribute which, GLint count, GLenum type, std::size_t from) {
    const auto at = static_cast<GLuint>(m_star.attributes[which]);
    glVertexAttribPointer(at, count, type, GL_TRUE, sizeof(Star), offset(from));
    glEnableVertexAttribArray(at);
  };
  attribute(At, 2, GL_SHORT, offsetof(Star, at));
  attribute(Kind, 4, GL_UNSIGNED_BYTE, offsetof(Star, size));
  attribute(Color, 3, GL_UNSIGNED_BYTE, offsetof(Star, color));
  glDrawArrays(GL_POINTS, 0, gpu.count);
  for (const GLint at : m_star.attributes) {
    glDisableVertexAttribArray(static_cast<GLuint>(at));
  }
  glBindBuffer(GL_ARRAY_BUFFER, 0);

  if (const auto meteor = art->meteor(); meteor.has_value()) {
    share(m_meteor);
    glUniform4fv(m_meteor.path, 1, meteor->path.data());
    glUniform1f(m_meteor.light, meteor->light);
    quad(m_meteor);
  }
  glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glActiveTexture(GL_TEXTURE0);
}

void TurningGalaxyProgram::destroy() {
  for (Loaded& loaded : m_loaded) {
    glDeleteTextures(static_cast<GLsizei>(loaded.textures.size()), loaded.textures.data());
    glDeleteBuffers(1, &loaded.stars);
  }
  m_loaded.clear();
  m_disc.program.destroy();
  m_star.program.destroy();
  m_meteor.program.destroy();
  m_tried = false;
}

void TurningGalaxyProgram::abandon() noexcept {
  m_loaded.clear();
  m_disc.program.abandon();
  m_star.program.abandon();
  m_meteor.program.abandon();
  m_tried = false;
}
