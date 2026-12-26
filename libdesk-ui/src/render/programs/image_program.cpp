#include "render/programs/image_program.h"
#include "render/programs/smooth_corner_glsl.h"

#include "render/core/texture_handle.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <stdexcept>

namespace {

  constexpr char kVertexShaderSource[] = R"(
precision highp float;

attribute vec2 a_position;
attribute vec2 a_texcoord;
uniform vec2 u_surface_size;
uniform vec2 u_size;
uniform vec2 u_tex_size;
uniform int u_fit_mode;
uniform vec4 u_uv_rect;
uniform mat3 u_transform;
varying vec2 v_texcoord;
varying vec2 v_local;

vec2 to_ndc(vec2 pixel_pos) {
    vec2 normalized = pixel_pos / u_surface_size;
    return vec2(normalized.x * 2.0 - 1.0, 1.0 - normalized.y * 2.0);
}

void main() {
    vec2 local = a_position * u_size;
    vec3 pixel = u_transform * vec3(local, 1.0);

    vec2 scale = vec2(1.0);
    if (u_fit_mode != 0 && u_tex_size.x > 0.0 && u_tex_size.y > 0.0 && u_size.x > 0.0 && u_size.y > 0.0) {
        float rect_aspect = u_size.x / u_size.y;
        float tex_aspect = u_tex_size.x / u_tex_size.y;
        if (u_fit_mode == 1) { // Cover
            if (tex_aspect > rect_aspect) {
                scale.x = rect_aspect / tex_aspect;
            } else {
                scale.y = tex_aspect / rect_aspect;
            }
        } else { // Contain
            if (tex_aspect > rect_aspect) {
                scale.y = tex_aspect / rect_aspect;
            } else {
                scale.x = rect_aspect / tex_aspect;
            }
        }
    }
    vec2 offset = (vec2(1.0) - scale) * 0.5;
    v_texcoord = u_uv_rect.xy + (offset + a_texcoord * scale) * u_uv_rect.zw;
    v_local = local;
    gl_Position = vec4(to_ndc(pixel.xy), 0.0, 1.0);
}
)";

  constexpr char kFragmentShaderSource[] = R"(
#extension GL_OES_standard_derivatives : require
precision highp float;

uniform sampler2D u_texture;
uniform vec4 u_tint;
uniform int u_monochrome;
uniform int u_alpha_mask;
uniform float u_opacity;
uniform vec2 u_size;
uniform float u_radius;
uniform vec4 u_border_color;
uniform float u_border_width;
uniform int u_scrim_enabled;
uniform vec2 u_scrim_direction;
uniform vec4 u_scrim_stops;
uniform vec4 u_scrim_color0;
uniform vec4 u_scrim_color1;
uniform vec4 u_scrim_color2;
uniform vec4 u_scrim_color3;
uniform int u_premultiplied;
uniform vec4 u_fade;
uniform vec2 u_fade_axis;
varying vec2 v_texcoord;
varying vec2 v_local;

// @smooth_corner

float edge_fade() {
    float f = 1.0;
    float at = dot(v_local, u_fade_axis);
    if (u_fade.y > u_fade.x) {
        f *= smoothstep(u_fade.x, u_fade.y, at);
    }
    if (u_fade.w > u_fade.z) {
        f *= 1.0 - smoothstep(u_fade.z, u_fade.w, at);
    }
    return f;
}

float rounded_rect_distance(vec2 centered, vec2 half_size, float radius) {
    return smooth_rounded_box(centered, half_size, radius);
}

float scrim_segment_t(float position, float start, float end) {
    return clamp((position - start) / max(end - start, 0.0001), 0.0, 1.0);
}

vec4 scrim_fill(float position) {
    vec4 stops = clamp(u_scrim_stops, vec4(0.0), vec4(1.0));
    stops.y = max(stops.y, stops.x);
    stops.z = max(stops.z, stops.y);
    stops.w = max(stops.w, stops.z);

    if (position <= stops.y) {
        return mix(u_scrim_color0, u_scrim_color1, scrim_segment_t(position, stops.x, stops.y));
    }
    if (position <= stops.z) {
        return mix(u_scrim_color1, u_scrim_color2, scrim_segment_t(position, stops.y, stops.z));
    }
    return mix(u_scrim_color2, u_scrim_color3, scrim_segment_t(position, stops.z, stops.w));
}

// Box-filter edge coverage, one device pixel wide: a pixel-aligned edge keeps 100% inside. The width comes from
// v_local, not the distance, whose derivative jumps at the corner kink of a square rect.
float coverage_for(float distance) {
    float pixel_width = max(0.5 * (length(dFdx(v_local)) + length(dFdy(v_local))), 1e-5);
    return clamp(0.5 - distance / pixel_width, 0.0, 1.0);
}

void main() {
    float radius = min(u_radius, min(u_size.x, u_size.y) * 0.5);
    vec2 centered = v_local - u_size * 0.5;
    float outer_distance = rounded_rect_distance(centered, u_size * 0.5, radius);
    float outer_coverage = coverage_for(outer_distance);
    if (outer_coverage <= 0.0) {
        discard;
    }

    vec2 sample_uv = clamp(v_texcoord, vec2(0.0), vec2(1.0));
    vec4 texel = texture2D(u_texture, sample_uv);
    if (v_texcoord.x < 0.0 || v_texcoord.x > 1.0 || v_texcoord.y < 0.0 || v_texcoord.y > 1.0) {
        texel = vec4(0.0);
    }
    if (u_premultiplied != 0) {
        gl_FragColor = texel * (u_opacity * edge_fade() * outer_coverage);
        return;
    }
    vec4 fill;
    if (u_monochrome != 0) {
        float coverage = u_alpha_mask != 0 ? texel.a : dot(texel.rgb, vec3(0.299, 0.587, 0.114)) * texel.a;
        fill = vec4(u_tint.rgb, coverage * u_tint.a);
    } else {
        fill = texel * u_tint;
    }
    if (u_scrim_enabled == 1) {
        vec2 scrim_uv = clamp(v_local / max(u_size, vec2(1.0)), vec2(0.0), vec2(1.0));
        vec4 scrim = scrim_fill(clamp(dot(scrim_uv, u_scrim_direction), 0.0, 1.0));
        fill.rgb = mix(fill.rgb, scrim.rgb, clamp(scrim.a, 0.0, 1.0));
    }
    fill *= vec4(1.0, 1.0, 1.0, u_opacity * edge_fade());

    if (u_border_width <= 0.0 || u_border_color.a <= 0.0) {
        float a = fill.a * outer_coverage;
        gl_FragColor = vec4(fill.rgb * a, a);
        return;
    }

    float inner_radius = max(radius - u_border_width, 0.0);
    vec2 inner_half = max(u_size * 0.5 - vec2(u_border_width), vec2(0.0));
    float inner_distance = rounded_rect_distance(centered, inner_half, inner_radius);
    float inner_coverage = coverage_for(inner_distance);

    // Match the rect shader: the border is a stroke ring, not a full-area
    // backplane behind transparent image pixels.
    vec3 border_pm = u_border_color.rgb * u_border_color.a * u_opacity;
    float border_a = u_border_color.a * u_opacity;
    vec3 fill_pm = fill.rgb * fill.a;

    vec3 interior_rgb = mix(border_pm, fill_pm, inner_coverage);
    float interior_a = mix(border_a, fill.a, inner_coverage);

    float out_a = interior_a * outer_coverage;
    gl_FragColor = vec4(interior_rgb * outer_coverage, out_a);
}
)";

} // namespace

void ImageProgram::ensureInitialized() {
  if (m_program.isValid()) {
    return;
  }

  m_uniforms.reset();
  m_program.create(kVertexShaderSource, smooth_corner::fragment(kFragmentShaderSource).c_str());
  m_positionLocation = glGetAttribLocation(m_program.id(), "a_position");
  m_texCoordLocation = glGetAttribLocation(m_program.id(), "a_texcoord");
  m_surfaceSizeLocation = glGetUniformLocation(m_program.id(), "u_surface_size");
  m_rectLocation = glGetUniformLocation(m_program.id(), "u_size");
  m_tintLocation = glGetUniformLocation(m_program.id(), "u_tint");
  m_monochromeLocation = glGetUniformLocation(m_program.id(), "u_monochrome");
  m_alphaMaskLocation = glGetUniformLocation(m_program.id(), "u_alpha_mask");
  m_opacityLocation = glGetUniformLocation(m_program.id(), "u_opacity");
  m_radiusLocation = glGetUniformLocation(m_program.id(), "u_radius");
  m_borderColorLocation = glGetUniformLocation(m_program.id(), "u_border_color");
  m_borderWidthLocation = glGetUniformLocation(m_program.id(), "u_border_width");
  m_texSizeLocation = glGetUniformLocation(m_program.id(), "u_tex_size");
  m_fitModeLocation = glGetUniformLocation(m_program.id(), "u_fit_mode");
  m_uvRectLocation = glGetUniformLocation(m_program.id(), "u_uv_rect");
  m_samplerLocation = glGetUniformLocation(m_program.id(), "u_texture");
  m_transformLocation = glGetUniformLocation(m_program.id(), "u_transform");
  m_scrimEnabledLocation = glGetUniformLocation(m_program.id(), "u_scrim_enabled");
  m_scrimDirectionLocation = glGetUniformLocation(m_program.id(), "u_scrim_direction");
  m_scrimStopsLocation = glGetUniformLocation(m_program.id(), "u_scrim_stops");
  m_scrimColor0Location = glGetUniformLocation(m_program.id(), "u_scrim_color0");
  m_scrimColor1Location = glGetUniformLocation(m_program.id(), "u_scrim_color1");
  m_scrimColor2Location = glGetUniformLocation(m_program.id(), "u_scrim_color2");
  m_scrimColor3Location = glGetUniformLocation(m_program.id(), "u_scrim_color3");
  m_premultipliedLocation = glGetUniformLocation(m_program.id(), "u_premultiplied");
  m_fadeLocation = glGetUniformLocation(m_program.id(), "u_fade");
  m_fadeAxisLocation = glGetUniformLocation(m_program.id(), "u_fade_axis");

  if (m_premultipliedLocation < 0 || m_fadeLocation < 0 || m_fadeAxisLocation < 0 || m_positionLocation < 0
      || m_texCoordLocation < 0
      || m_surfaceSizeLocation < 0
      || m_rectLocation < 0
      || m_tintLocation < 0
      || m_monochromeLocation < 0
      || m_alphaMaskLocation < 0
      || m_opacityLocation < 0
      || m_radiusLocation < 0
      || m_borderColorLocation < 0
      || m_borderWidthLocation < 0
      || m_texSizeLocation < 0
      || m_fitModeLocation < 0 || m_uvRectLocation < 0
      || m_samplerLocation < 0
      || m_transformLocation < 0
      || m_scrimEnabledLocation < 0
      || m_scrimDirectionLocation < 0
      || m_scrimStopsLocation < 0
      || m_scrimColor0Location < 0
      || m_scrimColor1Location < 0
      || m_scrimColor2Location < 0
      || m_scrimColor3Location < 0) {
    throw std::runtime_error("failed to query image shader locations");
  }
}

void ImageProgram::destroy() {
  m_uniforms.reset();
  m_program.destroy();
  m_positionLocation = -1;
  m_texCoordLocation = -1;
  m_surfaceSizeLocation = -1;
  m_rectLocation = -1;
  m_tintLocation = -1;
  m_monochromeLocation = -1;
  m_alphaMaskLocation = -1;
  m_opacityLocation = -1;
  m_radiusLocation = -1;
  m_borderColorLocation = -1;
  m_borderWidthLocation = -1;
  m_texSizeLocation = -1;
  m_fitModeLocation = -1;
  m_uvRectLocation = -1;
  m_samplerLocation = -1;
  m_transformLocation = -1;
  m_scrimEnabledLocation = -1;
  m_scrimDirectionLocation = -1;
  m_scrimStopsLocation = -1;
  m_scrimColor0Location = -1;
  m_scrimColor1Location = -1;
  m_scrimColor2Location = -1;
  m_scrimColor3Location = -1;
  m_premultipliedLocation = -1;
  m_fadeLocation = -1;
  m_fadeAxisLocation = -1;
}

void ImageProgram::abandon() noexcept {
  m_uniforms.reset();
  m_program.abandon();
}

namespace {
  thread_local std::uint64_t proofDirectDraws = 0;
  thread_local int proofOverrideMode = -1;
}
std::uint64_t imageStateProofDrawCount() noexcept { return proofDirectDraws; }
void imageStateProofSetMode(int mode) noexcept { proofOverrideMode = mode; }

void ImageProgram::draw(
    TextureId texture, float surfaceWidth, float surfaceHeight, float width, float height, const Color& tint,
    bool monochromeTint, bool alphaMaskTint, float opacity, float radius, const Color& borderColor, float borderWidth,
    int fitMode, float textureWidth, float textureHeight, const Mat3& transform, const ImageScrim& scrim,
    const std::array<float, 4>& uvRect, bool premultiplied, const ImageFade& fade
) const {
  if (!m_program.isValid() || texture == 0 || width <= 0.0F || height <= 0.0F) {
    return;
  }

  const std::array<GLfloat, 12> positions = {
      0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 1.0F, 0.0F, 1.0F, 1.0F,
  };

  const std::array<GLfloat, 12> texcoords = {
      0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 1.0F, 0.0F, 1.0F, 1.0F,
  };

  static const bool proofCount = std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_COUNT") != nullptr;
  if (proofCount) {
    ++proofDirectDraws;
  }
  m_program.use();
  // EXPERIMENT ONLY: both independent processes use the same executable and shader, not two builds.
  static const bool baseline = [] {
    const bool disabled = std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_BASELINE") != nullptr;
    std::fprintf(stderr, "image-state-proof mode=%s\n", disabled ? "baseline" : "candidate");
    const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    std::fprintf(stderr, "image-state-proof renderer=%s\n", renderer != nullptr ? renderer : "unknown");
    return disabled;
  }();
  const int proofMode = proofOverrideMode >= 0 ? proofOverrideMode : (baseline ? 0 : 1);
  if (m_proofLastMode != proofMode) {
    m_uniforms.reset(); // the baseline arm bypasses the cache; never reuse its stale assumptions
    m_proofLastMode = proofMode;
  }
  if (proofMode == 0) {
    glUniform2f(m_surfaceSizeLocation, surfaceWidth, surfaceHeight);
    glUniform2f(m_rectLocation, width, height);
    glUniform4f(m_tintLocation, tint.r, tint.g, tint.b, tint.a);
    glUniform1i(m_monochromeLocation, monochromeTint ? 1 : 0);
    glUniform1i(m_alphaMaskLocation, alphaMaskTint ? 1 : 0);
    glUniform1f(m_opacityLocation, opacity);
    glUniform1f(m_radiusLocation, std::max(0.0F, radius));
    glUniform4f(m_borderColorLocation, borderColor.r, borderColor.g, borderColor.b, borderColor.a);
    glUniform1f(m_borderWidthLocation, std::max(0.0F, borderWidth));
    glUniform2f(m_texSizeLocation, textureWidth, textureHeight);
    glUniform1i(m_fitModeLocation, fitMode);
    glUniform4f(m_uvRectLocation, uvRect[0], uvRect[1], uvRect[2], uvRect[3]);
    glUniformMatrix3fv(m_transformLocation, 1, GL_FALSE, transform.m.data());
    glUniform1i(m_scrimEnabledLocation, scrim.enabled ? 1 : 0);
    glUniform2f(
        m_scrimDirectionLocation, scrim.direction == GradientDirection::Horizontal ? 1.0F : 0.0F,
        scrim.direction == GradientDirection::Vertical ? 1.0F : 0.0F
    );
    const auto& scrim0 = scrim.stops[0];
    const auto& scrim1 = scrim.stops[1];
    const auto& scrim2 = scrim.stops[2];
    const auto& scrim3 = scrim.stops[3];
    glUniform4f(m_scrimStopsLocation, scrim0.position, scrim1.position, scrim2.position, scrim3.position);
    glUniform4f(m_scrimColor0Location, scrim0.color.r, scrim0.color.g, scrim0.color.b, scrim0.color.a);
    glUniform4f(m_scrimColor1Location, scrim1.color.r, scrim1.color.g, scrim1.color.b, scrim1.color.a);
    glUniform4f(m_scrimColor2Location, scrim2.color.r, scrim2.color.g, scrim2.color.b, scrim2.color.a);
    glUniform4f(m_scrimColor3Location, scrim3.color.r, scrim3.color.g, scrim3.color.b, scrim3.color.a);
    glUniform1i(m_premultipliedLocation, premultiplied ? 1 : 0);
    glUniform4f(m_fadeLocation, fade.stops[0], fade.stops[1], fade.stops[2], fade.stops[3]);
    glUniform2f(m_fadeAxisLocation, fade.horizontal ? 1.0F : 0.0F, fade.horizontal ? 0.0F : 1.0F);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture.value()));
    glUniform1i(m_samplerLocation, 0);
  } else {
    // Third arm keeps geometry/link constants cached, uploads every active material value directly.
    // This probes whether material comparison costs are responsible for the heavily changing style case.
    const auto directMaterial = [&](Uniform key) {
      if (proofMode != 2) return false;
      switch (key) {
      case Uniform::SurfaceSize: case Uniform::Rect: case Uniform::TexSize:
      case Uniform::UvRect: case Uniform::Transform: case Uniform::Sampler:
        return false;
      default: return true;
      }
    };
    const auto uniform1i = [&](Uniform key, GLint location, GLint value) {
      if (directMaterial(key) || m_uniforms.changed(key, std::array{value})) {
        glUniform1i(location, value);
      }
    };
    const auto uniform1f = [&](Uniform key, GLint location, GLfloat value) {
      if (directMaterial(key) || m_uniforms.changed(key, std::array{value})) {
        glUniform1f(location, value);
      }
    };
    const auto uniform2f = [&](Uniform key, GLint location, GLfloat x, GLfloat y) {
      if (directMaterial(key) || m_uniforms.changed(key, std::array{x, y})) {
        glUniform2f(location, x, y);
      }
    };
    const auto uniform4f = [&](Uniform key, GLint location, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
      if (directMaterial(key) || m_uniforms.changed(key, std::array{x, y, z, w})) {
        glUniform4f(location, x, y, z, w);
      }
    };
    uniform2f(Uniform::SurfaceSize, m_surfaceSizeLocation, surfaceWidth, surfaceHeight);
    uniform2f(Uniform::Rect, m_rectLocation, width, height);
    uniform1f(Uniform::Opacity, m_opacityLocation, opacity);
    uniform1f(Uniform::Radius, m_radiusLocation, std::max(0.0F, radius));
    uniform1i(Uniform::FitMode, m_fitModeLocation, fitMode);
    if (fitMode != 0) {
      uniform2f(Uniform::TexSize, m_texSizeLocation, textureWidth, textureHeight);
    }
    uniform4f(Uniform::UvRect, m_uvRectLocation, uvRect[0], uvRect[1], uvRect[2], uvRect[3]);
    if (m_uniforms.changed(Uniform::Transform, transform.m)) {
      glUniformMatrix3fv(m_transformLocation, 1, GL_FALSE, transform.m.data());
    }
    uniform1i(Uniform::Premultiplied, m_premultipliedLocation, premultiplied ? 1 : 0);
    // The fragment shader returns before any straight-alpha material uniforms in this mode.
    // A skipped uniform keeps its last uploaded cache value; a later active branch still compares and uploads it.
    if (!premultiplied) {
      uniform4f(Uniform::Tint, m_tintLocation, tint.r, tint.g, tint.b, tint.a);
      uniform1i(Uniform::Monochrome, m_monochromeLocation, monochromeTint ? 1 : 0);
      if (monochromeTint) {
        uniform1i(Uniform::AlphaMask, m_alphaMaskLocation, alphaMaskTint ? 1 : 0);
      }
      uniform1f(Uniform::BorderWidth, m_borderWidthLocation, std::max(0.0F, borderWidth));
      if (borderWidth > 0.0F) {
        uniform4f(Uniform::BorderColor, m_borderColorLocation, borderColor.r, borderColor.g, borderColor.b, borderColor.a);
      }
      uniform1i(Uniform::ScrimEnabled, m_scrimEnabledLocation, scrim.enabled ? 1 : 0);
      if (scrim.enabled) {
        uniform2f(
            Uniform::ScrimDirection, m_scrimDirectionLocation,
            scrim.direction == GradientDirection::Horizontal ? 1.0F : 0.0F,
            scrim.direction == GradientDirection::Vertical ? 1.0F : 0.0F
        );
        const auto& scrim0 = scrim.stops[0];
        const auto& scrim1 = scrim.stops[1];
        const auto& scrim2 = scrim.stops[2];
        const auto& scrim3 = scrim.stops[3];
        uniform4f(Uniform::ScrimStops, m_scrimStopsLocation, scrim0.position, scrim1.position, scrim2.position, scrim3.position);
        uniform4f(Uniform::ScrimColor0, m_scrimColor0Location, scrim0.color.r, scrim0.color.g, scrim0.color.b, scrim0.color.a);
        uniform4f(Uniform::ScrimColor1, m_scrimColor1Location, scrim1.color.r, scrim1.color.g, scrim1.color.b, scrim1.color.a);
        uniform4f(Uniform::ScrimColor2, m_scrimColor2Location, scrim2.color.r, scrim2.color.g, scrim2.color.b, scrim2.color.a);
        uniform4f(Uniform::ScrimColor3, m_scrimColor3Location, scrim3.color.r, scrim3.color.g, scrim3.color.b, scrim3.color.a);
      }
    }
    uniform4f(Uniform::Fade, m_fadeLocation, fade.stops[0], fade.stops[1], fade.stops[2], fade.stops[3]);
    if (!(fade.stops[1] <= fade.stops[0] && fade.stops[3] <= fade.stops[2])) {
      uniform2f(Uniform::FadeAxis, m_fadeAxisLocation, fade.horizontal ? 1.0F : 0.0F, fade.horizontal ? 0.0F : 1.0F);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture.value()));
    uniform1i(Uniform::Sampler, m_samplerLocation, 0);
  }
  const auto posAttr = static_cast<GLuint>(m_positionLocation);
  const auto texAttr = static_cast<GLuint>(m_texCoordLocation);
  glVertexAttribPointer(posAttr, 2, GL_FLOAT, GL_FALSE, 0, positions.data());
  glVertexAttribPointer(texAttr, 2, GL_FLOAT, GL_FALSE, 0, texcoords.data());
  glEnableVertexAttribArray(posAttr);
  glEnableVertexAttribArray(texAttr);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glDisableVertexAttribArray(posAttr);
  glDisableVertexAttribArray(texAttr);
}
