#include "render/programs/sakura_program.h"

#include "core/log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {

  constexpr Logger kLog("live-sakura");

  constexpr const char* kPictureVertex = R"(
precision highp float;
attribute vec2 a_place;   // on the surface, 0 to 1, up
attribute vec4 a_give;    // what the wind adds to where the front (xy) and the middle (zw) are read
attribute vec2 a_light;   // the sun through the leaves; the rays
uniform vec4 u_crop;      // the part of the drawing shown: corner, size
uniform vec2 u_drift;     // the slow drift of the view
uniform mat3 u_place;     // from the surface, 0 to 1 down, to clip space
varying vec2 v_place, v_sky, v_far, v_middle, v_front, v_light;
void main() {
  vec2 z = (u_crop.xy + a_place * u_crop.zw - 0.5) * 0.965 + 0.5;
  v_place = a_place;
  v_sky = z + u_drift * 0.12;
  v_far = z + u_drift * 0.35;
  v_middle = z + u_drift * 0.9 + a_give.zw;
  v_front = z + u_drift * 1.6 + a_give.xy;
  v_light = a_light;
  gl_Position = vec4((u_place * vec3(a_place.x, 1.0 - a_place.y, 1.0)).xy, 0.0, 1.0);
}
)";

  // What the picture and the petals share: the layers, and how light becomes a colour.
  constexpr const char* kLook = R"(
#extension GL_OES_standard_derivatives : enable
precision highp float;
uniform sampler2D u_sky, u_far, u_middle, u_front, u_sun, u_glow;
uniform float u_night, u_flicker, u_opacity;
vec3 lit(vec3 c) { return c * c * 2.0; }   // the layers keep the root of half the light
vec4 rows(vec2 p) { return vec4(p.x, 1.0 - p.y, 0.0, 0.0); }
float grain(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }
vec3 finish(vec3 c, vec2 at) {
  c = max(mix(vec3(dot(c, vec3(0.25, 0.65, 0.1))), c, 1.06), 0.0);
  float knee = mix(0.60, 0.52, u_night);
  c = mix(c, knee + (1.0 - knee) * (1.0 - exp((knee - c) / (1.0 - knee) * mix(0.92, 0.95, u_night))), step(knee, c));
  c *= 1.0 - mix(0.10, 0.30, u_night) * smoothstep(0.25, 0.95, length((at - 0.5) * vec2(1.25, 1.0)));
  return mix(c * 12.92, 1.055 * pow(max(c, vec3(1e-6)), vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c));
}
)";

  constexpr const char* kPictureFragment = R"(
varying vec2 v_place, v_sky, v_far, v_middle, v_front, v_light;
void main() {
  vec3 c = lit(texture2D(u_sky, rows(v_sky).xy).rgb);
  vec4 f = texture2D(u_far, rows(v_far).xy);
  c = c * (1.0 - f.a) + lit(f.rgb);
  f = texture2D(u_middle, rows(v_middle).xy);
  c = c * (1.0 - f.a) + lit(f.rgb);
  f = texture2D(u_front, rows(v_front).xy);
  if (f.a > 0.0) {
    float sun = texture2D(u_sun, rows(v_front).xy).r;
    c = c * (1.0 - f.a) + lit(f.rgb) * mix(u_flicker, v_light.x, sun);
  }
  c += lit(texture2D(u_glow, rows(v_front).xy).rgb) * 0.125 + vec3(0.07, 0.062, 0.045) * v_light.y;
  c = finish(c, v_place) + (grain(gl_FragCoord.xy) - 0.5) / 255.0;
  gl_FragColor = vec4(c, 1.0) * u_opacity;
}
)";

  constexpr const char* kPetalVertex = R"(
precision highp float;
attribute vec2 a_point;   // on the petal: across, and from its root to its tip
uniform mat3 u_turn;
uniform vec2 u_at, u_size;      // its middle, 0 to 1 up; how long it is in parts of the surface
uniform vec3 u_bend;            // hollow, curl, wave
uniform mat3 u_place;
varying vec2 v_point, v_at;
varying vec3 v_normal, v_across;
vec3 petal(vec2 p) {
  float s = clamp(p.y, 0.0, 1.15);
  float z = u_bend.x * pow(abs(p.x) / 0.45, 2.0) * (0.35 + 0.65 * s) + u_bend.y * pow(s, 2.2) - 0.10 * sin(s * 3.14)
      + 0.03 * s * s * s * (sin(15.0 * p.x + 1.0) + 0.6 * sin(26.0 * p.x + u_bend.z));
  return vec3(p.x, p.y - 0.5, z);
}
void main() {
  vec3 p = petal(a_point);
  vec3 x = petal(a_point + vec2(0.01, 0.0)) - p, y = petal(a_point + vec2(0.0, 0.01)) - p;
  p = u_turn * p;
  v_across = normalize(u_turn * x);
  v_normal = normalize(cross(v_across, normalize(u_turn * y)));
  v_point = a_point;
  v_at = u_at + p.xy / (1.0 - p.z * 0.10) * u_size;
  gl_Position = vec4((u_place * vec3(v_at.x, 1.0 - v_at.y, 1.0)).xy, 0.0, 1.0);
}
)";

  // A petal of pink glass: it bends what is behind it, and the light of its rim and its veins is its own.
  constexpr const char* kPetalFragment = R"(
varying vec2 v_point, v_at;
varying vec3 v_normal, v_across;
uniform vec4 u_petal;     // seed, blur (px), length (px), 1: in front of the flowers
uniform vec2 u_size;
uniform vec4 u_crop, u_give;
uniform vec2 u_drift;
uniform vec3 u_toward, u_key, u_around, u_up, u_down;
float h2(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float n2(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(h2(i), h2(i + vec2(1.0, 0.0)), f.x), mix(h2(i + vec2(0.0, 1.0)), h2(i + vec2(1.0, 1.0)), f.x), f.y);
}
vec2 lay(vec2 p) { return (u_crop.xy + p * u_crop.zw - 0.5) * 0.965 + 0.5; }
vec4 flowers(vec2 p, float soft) { return texture2D(u_front, rows(lay(p) + u_drift * 1.6 + u_give.xy).xy, soft); }
vec3 behind(vec2 p, float soft) {
  vec2 z = lay(p);
  vec3 c = lit(texture2D(u_sky, rows(z + u_drift * 0.12).xy, soft).rgb);
  vec4 f = texture2D(u_far, rows(z + u_drift * 0.35).xy);
  c = c * (1.0 - f.a) + lit(f.rgb);
  f = texture2D(u_middle, rows(z + u_drift * 0.9 + u_give.zw).xy, soft);
  c = c * (1.0 - f.a) + lit(f.rgb);
  if (u_petal.w > 0.5) { f = flowers(p, soft); c = c * (1.0 - f.a) + lit(f.rgb); }
  return c;
}
float edge(vec2 p) {
  float x = abs(p.x);
  float s = p.y + 0.13 * pow(max(1.0 - x / 0.17, 0.0), 1.6) * pow(clamp(p.y, 0.0, 1.2), 6.0);
  float t = clamp(s, 0.0, 1.0);
  float h = 0.47 * pow(t, 0.60) * sqrt(max(1.0 - pow(t, 3.6), 0.0)) * 1.16 + 0.028 * (1.0 - s);
  if (s > 1.0) h = (1.0 - s) * 3.0;
  if (s < 0.0) h = s * 2.0 + 0.02;
  return h - x;
}
void main() {
  vec2 q = v_point;
  float blur = u_petal.y, size = u_petal.z;
  float f = edge(q);
  vec2 g = vec2(edge(q + vec2(0.004, 0.0)) - edge(q - vec2(0.004, 0.0)), edge(q + vec2(0.0, 0.004)) - edge(q - vec2(0.0, 0.004))) / 0.008;
  vec2 slope = vec2(dot(g, dFdx(q)), dot(g, dFdy(q)));
  float steep = max(length(slope), 1e-5);
  float reach = min(max(blur, 0.55), 0.16 / steep);
  // Where the outline is steep the estimate is short: the petal's size holds it.
  float d = min(f / steep, f * size * 1.2 + reach * 0.2);
  float cover = smoothstep(-reach, reach, d);
  if (cover < 0.003) discard;
  float keen = exp(-blur * 0.45), s = clamp(q.y, 0.0, 1.0), soft = clamp(log2(blur * 0.6 + 1.0), 0.0, 4.0) + 1.0;
  float seed = u_petal.x;
  vec3 n = normalize(v_normal);
  float vein = sin((q.x / (0.2 + 0.5 * s)) * 34.0 + 2.0 * n2(q * vec2(9.0, 3.0) + seed) + seed) * 0.5 + 0.5 * n2(vec2(q.x * 40.0, q.y * 5.0) + seed) - 0.25;
  n = normalize(n + v_across * (vein * 0.075 + (n2(q * 7.0 + seed) - 0.5) * 0.22) * exp(-blur * 0.25));
  if (n.z < 0.0) n = -n;
  // The rim is thick and round, like poured glass.
  float lip = exp(-pow(max(d, 0.0) / max(size * 0.085, 2.0), 1.35)) * keen;
  vec3 round_ = normalize(vec3(mix(n.xy, -slope / steep * 1.25, lip * 0.80), n.z));
  float nz = max(n.z, 0.08);
  vec3 deep = mix(vec3(0.80, 0.10, 0.30), vec3(0.62, 0.09, 0.34), u_night);
  vec3 middle = mix(vec3(0.97, 0.36, 0.55), vec3(0.95, 0.36, 0.62), u_night);
  vec3 pale = mix(vec3(1.0, 0.79, 0.86), vec3(1.0, 0.70, 0.87), u_night);
  float ss = s + 0.12 * (n2(vec2(q.x * 24.0, q.y * 2.0) + seed) - 0.5);
  vec3 tint = mix(mix(deep, middle, smoothstep(0.0, 0.26, ss)), pale, smoothstep(0.22, 0.66, ss));
  vec3 through = pow(tint, vec3(mix(0.62, 0.50, u_night) * clamp(1.0 / nz, 1.0, 3.0) * (1.0 + 0.5 * lip)));
  vec2 bent = (n.xy * 0.75 - round_.xy * lip * 1.6) * (u_size * 0.75 + 0.012);
  vec3 seen = behind(v_at + bent, soft) * through;
  vec3 body = tint * (u_around + u_key * (0.42 * max(dot(n, u_toward), 0.0) + 0.62 * max(dot(-n, u_toward), 0.0)));
  float over = u_petal.w > 0.5 ? flowers(v_at, soft + 2.0).a : 0.0;
  vec3 c = mix(seen, body, mix(0.16, 0.52, u_night) + 0.10 * (1.0 - s) + over * mix(0.34, 0.18, u_night));
  float shine = 0.04 + 0.96 * pow(1.0 - max(mix(nz, round_.z, lip), 0.05), 4.0);
  vec3 back = reflect(vec3(0.0, 0.0, -1.0), round_);
  vec3 sky = mix(u_down, u_up, smoothstep(-0.6, 0.8, back.y));
  sky += u_key * smoothstep(0.80, 0.97, dot(back, normalize(vec3(u_toward.xy, abs(u_toward.z) + 0.3)))) * 1.1;
  c = mix(c, sky, min(shine * 0.8, 0.9));
  float spot = max(dot(back, normalize(vec3(u_toward.xy * 0.8, abs(u_toward.z) + 0.5))), 0.0);
  c += u_key * (pow(spot, 90.0) * 0.9 + pow(spot, 12.0) * 0.06 * lip) * mix(0.35, 1.0, keen);
  c += (0.5 + 0.5 * cos(6.2832 * (1.1 * nz + 0.35 * s + vec3(0.0, 0.33, 0.67)))) * (u_around + u_key * 0.3) * mix(0.045, 0.075, u_night) * (1.0 - nz * 0.7);
  float rim = exp(-max(d, 0.0) / (1.1 + size * 0.012));
  c = mix(c, mix(tint * 0.45 + 0.55, tint * 0.8 + 0.2, 1.0 - u_night) * (u_around + u_key * 0.5), rim * (mix(0.10, 0.30, u_night) + over * 0.22) * keen);
  if (u_petal.w < 0.5) cover *= 1.0 - flowers(v_at, 0.0).a;
  gl_FragColor = vec4(finish(c, v_at), 1.0) * (cover * mix(1.0, 0.93, step(1.5, blur)) * u_opacity);
}
)";

  constexpr const char* kMoteVertex = R"(
precision highp float;
attribute vec2 a_corner;
uniform vec4 u_mote;   // middle, 0 to 1 up; size in parts of the surface
uniform mat3 u_place;
varying vec2 v_corner;
void main() {
  v_corner = a_corner * 2.0 - 1.0;
  vec2 p = u_mote.xy + v_corner * u_mote.zw;
  gl_Position = vec4((u_place * vec3(p.x, 1.0 - p.y, 1.0)).xy, 0.0, 1.0);
}
)";

  constexpr const char* kMoteFragment = R"(
varying vec2 v_corner;
uniform vec3 u_color;
void main() {
  float r = length(v_corner) * 2.6;
  gl_FragColor = vec4(u_color * (smoothstep(1.05, 0.75, r) * 0.55 + exp(-r * r * 0.9) * 0.22) * u_opacity, 0.0);
}
)";

  struct Light {
    std::array<float, 3> toward, key, around, up, down;
  };
  constexpr Light kDay{
      {-0.5210F, 0.5511F, -0.6513F},
      {2.3F, 2.05F, 1.7F},
      {0.62F, 0.60F, 0.66F},
      {0.55F, 0.78F, 1.05F},
      {1.0F, 0.80F, 0.80F}
  };
  constexpr Light kNight{
      {-0.6208F, 0.4206F, -0.6609F},
      {0.85F, 0.98F, 1.45F},
      {0.30F, 0.20F, 0.32F},
      {0.14F, 0.20F, 0.48F},
      {0.42F, 0.16F, 0.22F}
  };

  constexpr int kPetalNet = 14;
  constexpr std::array<GLfloat, 8> kQuad = {0, 0, 1, 0, 0, 1, 1, 1};

  std::vector<GLushort> netIndices(int across, int down) {
    std::vector<GLushort> out;
    for (int y = 0; y < down; ++y) {
      for (int x = 0; x < across; ++x) {
        const int at = y * (across + 1) + x;
        for (const int corner : {at, at + 1, at + across + 1, at + across + 1, at + 1, at + across + 2}) {
          out.push_back(static_cast<GLushort>(corner));
        }
      }
    }
    return out;
  }

  const void* offset(std::size_t bytes) { return reinterpret_cast<const void*>(bytes); }

} // namespace

bool SakuraProgram::ensurePrograms() {
  if (m_tried) {
    return m_picture.program.isValid();
  }
  m_tried = true;
  // Its layers are as large as the screen, of any size, and are read at smaller sizes too.
  const auto* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  if (version == nullptr || std::strstr(version, "OpenGL ES 2") != nullptr) {
    kLog.info("stands still: the graphics driver has no OpenGL ES 3");
    return false;
  }
  try {
    const std::string look(kLook + 1); // from the first line on, where #extension has to be
    m_picture.create(kPictureVertex, look + kPictureFragment);
    m_petal.create(kPetalVertex, look + kPetalFragment);
    m_mote.create(kMoteVertex, look + kMoteFragment);
  } catch (const std::runtime_error& error) {
    kLog.warn("{}", error.what());
    m_picture.program.destroy();
    m_petal.program.destroy();
    m_mote.program.destroy();
    return false;
  }

  std::vector<GLfloat> petal;
  for (int y = 0; y <= kPetalNet; ++y) {
    for (int x = 0; x <= kPetalNet; ++x) {
      petal.push_back(-0.66F + 1.32F * static_cast<float>(x) / kPetalNet);
      petal.push_back(-0.12F + 1.24F * static_cast<float>(y) / kPetalNet);
    }
  }
  const std::vector<GLushort> petalIndices = netIndices(kPetalNet, kPetalNet);
  const std::vector<GLushort> pictureIndices = netIndices(live::Sakura::kAcross, live::Sakura::kDown);
  m_petalCount = static_cast<GLsizei>(petalIndices.size());
  m_pictureCount = static_cast<GLsizei>(pictureIndices.size());
  glGenBuffers(static_cast<GLsizei>(m_buffers.size()), m_buffers.data());
  const auto fill = [](GLenum target, GLuint buffer, const auto& data) {
    glBindBuffer(target, buffer);
    glBufferData(target, static_cast<GLsizeiptr>(data.size() * sizeof(data[0])), data.data(), GL_STATIC_DRAW);
  };
  fill(GL_ARRAY_BUFFER, m_buffers[PetalNet], petal);
  fill(GL_ELEMENT_ARRAY_BUFFER, m_buffers[PetalIndices], petalIndices);
  fill(GL_ELEMENT_ARRAY_BUFFER, m_buffers[PictureIndices], pictureIndices);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  return true;
}

void SakuraProgram::Stage::create(const char* vertex, const std::string& fragment) {
  program.create(vertex, fragment.c_str());
  const GLuint id = program.id();
  const auto at = [id](const char* name) { return glGetUniformLocation(id, name); };
  crop = at("u_crop");
  drift = at("u_drift");
  place = at("u_place");
  night = at("u_night");
  flicker = at("u_flicker");
  opacity = at("u_opacity");
  turn = at("u_turn");
  middle = at("u_at");
  size = at("u_size");
  bend = at("u_bend");
  petal = at("u_petal");
  give = at("u_give");
  toward = at("u_toward");
  key = at("u_key");
  around = at("u_around");
  up = at("u_up");
  down = at("u_down");
  mote = at("u_mote");
  color = at("u_color");
  for (std::size_t i = 0; i < kSamplers.size(); ++i) {
    samplers[i] = at(kSamplers[i]);
  }
  for (std::size_t i = 0; i < attributes.size(); ++i) {
    attributes[i] = glGetAttribLocation(id, kAttributes[i]);
  }
}

const SakuraProgram::Loaded& SakuraProgram::loaded(const std::shared_ptr<const live::Sakura>& art) {
  if (const auto it = std::ranges::find(m_loaded, art->id(), &Loaded::id); it != m_loaded.end()) {
    return *it;
  }
  // Those that nobody holds any more leave when a new one comes.
  std::erase_if(m_loaded, [](Loaded& old) {
    if (!old.art.expired()) {
      return false;
    }
    glDeleteTextures(static_cast<GLsizei>(old.textures.size()), old.textures.data());
    return true;
  });
  Loaded fresh{.art = art, .id = art->id()};
  glGenTextures(static_cast<GLsizei>(fresh.textures.size()), fresh.textures.data());
  glActiveTexture(GL_TEXTURE0);
  std::size_t bytes = 0;
  for (std::size_t i = 0; i < fresh.textures.size(); ++i) {
    live::Sakura::Pixels& layer = art->layers()[i];
    glBindTexture(GL_TEXTURE_2D, fresh.textures[i]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    // How much of a spot is the sun's is one number.
    const bool single = i == live::Sakura::Sun;
    if (single) {
      const std::size_t pixels = layer.rgba.size() / 4;
      for (std::size_t p = 0; p < pixels; ++p) {
        layer.rgba[p] = layer.rgba[p * 4];
      }
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    const GLenum format = single ? GL_LUMINANCE : GL_RGBA;
    glTexImage2D(
        GL_TEXTURE_2D, 0, static_cast<GLint>(format), layer.width, layer.height, 0, format, GL_UNSIGNED_BYTE,
        layer.rgba.data()
    );
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glGenerateMipmap(GL_TEXTURE_2D);
    bytes += static_cast<std::size_t>(layer.width) * static_cast<std::size_t>(layer.height) * (single ? 1 : 4) * 4 / 3;
    std::vector<std::uint8_t>().swap(layer.rgba);
  }
  kLog.info("{} on the GPU: {} MiB", art->night() ? "night" : "day", (bytes + 524288) / 1048576);
  m_loaded.push_back(std::move(fresh));
  return m_loaded.back();
}

void SakuraProgram::share(const Stage& stage, const live::Sakura& art, const Mat3& place) const {
  stage.program.use();
  for (std::size_t i = 0; i < stage.samplers.size(); ++i) {
    glUniform1i(stage.samplers[i], static_cast<GLint>(i));
  }
  const Light& light = art.night() ? kNight : kDay;
  glUniform4fv(stage.crop, 1, m_frame.crop.data());
  glUniform2fv(stage.drift, 1, m_frame.drift.data());
  glUniformMatrix3fv(stage.place, 1, GL_FALSE, place.m.data());
  glUniform1f(stage.night, art.night() ? 1.0F : 0.0F);
  glUniform1f(stage.flicker, m_frame.flicker);
  glUniform3fv(stage.toward, 1, light.toward.data());
  glUniform3fv(stage.key, 1, light.key.data());
  glUniform3fv(stage.around, 1, light.around.data());
  glUniform3fv(stage.up, 1, light.up.data());
  glUniform3fv(stage.down, 1, light.down.data());
}

void SakuraProgram::drawPetals(std::size_t from, std::size_t to, float width, float height, float opacity) const {
  const auto point = static_cast<GLuint>(m_petal.attributes[Point]);
  glBindBuffer(GL_ARRAY_BUFFER, m_buffers[PetalNet]);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_buffers[PetalIndices]);
  glVertexAttribPointer(point, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
  glEnableVertexAttribArray(point);
  for (std::size_t i = from; i < to; ++i) {
    const live::Sakura::Petal& petal = m_frame.petals[i];
    glUniformMatrix3fv(m_petal.turn, 1, GL_FALSE, petal.turn.m.data());
    glUniform2f(m_petal.middle, petal.x, petal.y);
    glUniform2f(m_petal.size, petal.length / width, petal.length / height);
    glUniform3fv(m_petal.bend, 1, petal.bend.data());
    glUniform4f(m_petal.petal, petal.seed, petal.blur, petal.length, petal.before ? 1.0F : 0.0F);
    glUniform4fv(m_petal.give, 1, petal.give.data());
    glUniform1f(m_petal.opacity, petal.opacity * opacity);
    glDrawElements(GL_TRIANGLES, m_petalCount, GL_UNSIGNED_SHORT, nullptr);
  }
  glDisableVertexAttribArray(point);
}

void SakuraProgram::draw(const LiveArtDraw& d) {
  const auto art = std::static_pointer_cast<const live::Sakura>(d.art);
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
  art->frame(static_cast<int>(width), static_cast<int>(height), m_frame);
  // From the node, 0 to 1 down, to clip space.
  const Mat3 place = Mat3::translation(-1.0F, 1.0F)
      * Mat3::scale(2.0F / d.surfaceWidth, -2.0F / d.surfaceHeight)
      * d.transform
      * Mat3::scale(d.width, d.height);
  for (std::size_t i = 0; i < gpu.textures.size(); ++i) {
    glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + i));
    glBindTexture(GL_TEXTURE_2D, gpu.textures[i]);
  }

  share(m_picture, *art, place);
  glUniform1f(m_picture.opacity, opacity);
  glBindBuffer(GL_ARRAY_BUFFER, m_buffers[PictureNet]);
  glBufferData(
      GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(m_frame.net.size() * sizeof(live::Sakura::Corner)), m_frame.net.data(),
      GL_STREAM_DRAW
  );
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_buffers[PictureIndices]);
  using Corner = live::Sakura::Corner;
  const std::array<std::pair<Attribute, std::pair<GLint, std::size_t>>, 3> net = {{
      {Place, {2, offsetof(Corner, x)}},
      {Gives, {4, offsetof(Corner, give)}},
      {Lights, {2, offsetof(Corner, sun)}},
  }};
  for (const auto& [attribute, layout] : net) {
    const auto at = static_cast<GLuint>(m_picture.attributes[attribute]);
    glVertexAttribPointer(at, layout.first, GL_FLOAT, GL_FALSE, sizeof(Corner), offset(layout.second));
    glEnableVertexAttribArray(at);
  }
  // What covers all needs no mixing.
  const bool solid = opacity >= 1.0F && !ShaderProgram::hasClips();
  if (solid) {
    glDisable(GL_BLEND);
  }
  glDrawElements(GL_TRIANGLES, m_pictureCount, GL_UNSIGNED_SHORT, nullptr);
  if (solid) {
    glEnable(GL_BLEND);
  }
  for (const auto& [attribute, layout] : net) {
    glDisableVertexAttribArray(static_cast<GLuint>(m_picture.attributes[attribute]));
  }

  share(m_petal, *art, place);
  drawPetals(0, m_frame.near, width, height, opacity);

  share(m_mote, *art, place);
  glUniform1f(m_mote.opacity, opacity);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  const auto corner = static_cast<GLuint>(m_mote.attributes[MoteCorner]);
  glVertexAttribPointer(corner, 2, GL_FLOAT, GL_FALSE, 0, kQuad.data());
  glEnableVertexAttribArray(corner);
  for (const live::Sakura::Mote& mote : m_frame.motes) {
    glUniform4f(m_mote.mote, mote.x, mote.y, mote.radius / width, mote.radius / height);
    glUniform3fv(m_mote.color, 1, mote.color.data());
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }
  glDisableVertexAttribArray(corner);

  if (m_frame.near < m_frame.petals.size()) {
    share(m_petal, *art, place);
    drawPetals(m_frame.near, m_frame.petals.size(), width, height, opacity);
  }
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glActiveTexture(GL_TEXTURE0);
}

void SakuraProgram::destroy() {
  for (Loaded& loaded : m_loaded) {
    glDeleteTextures(static_cast<GLsizei>(loaded.textures.size()), loaded.textures.data());
  }
  m_loaded.clear();
  glDeleteBuffers(static_cast<GLsizei>(m_buffers.size()), m_buffers.data());
  m_buffers = {};
  m_picture.program.destroy();
  m_petal.program.destroy();
  m_mote.program.destroy();
  m_tried = false;
}

void SakuraProgram::abandon() noexcept {
  m_loaded.clear();
  m_buffers = {};
  m_picture.program.abandon();
  m_petal.program.abandon();
  m_mote.program.abandon();
  m_tried = false;
}
