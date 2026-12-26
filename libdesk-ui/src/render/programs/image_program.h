#pragma once

#include "render/core/color.h"
#include "render/core/mat3.h"
#include "render/core/render_styles.h"
#include "render/core/shader_program.h"

#include <GLES2/gl2.h>
#include <array>
#include <cstdint>
#include <cstring>

class TextureId;

class ImageProgram {
public:
  ImageProgram() = default;
  ~ImageProgram() = default;

  ImageProgram(const ImageProgram&) = delete;
  ImageProgram& operator=(const ImageProgram&) = delete;

  void ensureInitialized();
  void destroy();
  void abandon() noexcept;

  void draw(
      TextureId texture, float surfaceWidth, float surfaceHeight, float width, float height, const Color& tint,
      bool monochromeTint, bool alphaMaskTint, float opacity, float radius = 0.0F,
      const Color& borderColor = {0.0F, 0.0F, 0.0F, 0.0F}, float borderWidth = 0.0F, int fitMode = 0,
      float textureWidth = 0.0F, float textureHeight = 0.0F, const Mat3& transform = Mat3::identity(),
      const ImageScrim& scrim = {}, const std::array<float, 4>& uvRect = {0.0F, 0.0F, 1.0F, 1.0F},
      bool premultiplied = false, const ImageFade& fade = {}
  ) const;

private:
  enum class Uniform : std::uint8_t {
    SurfaceSize, Rect, Tint, Monochrome, AlphaMask, Opacity, Radius,
    BorderColor, BorderWidth, TexSize, FitMode, UvRect, Transform, ScrimEnabled,
    ScrimDirection, ScrimStops, ScrimColor0, ScrimColor1, ScrimColor2, ScrimColor3,
    Premultiplied, Fade, FadeAxis, Sampler, Count
  };

  // Only values owned by this linked program. Texture and clipping state are
  // still bound on every draw; shader recreation or context loss clears this.
  struct UniformCache {
    static constexpr auto kCount = static_cast<std::size_t>(Uniform::Count);
    std::array<std::array<std::uint32_t, 9>, kCount> values{};
    std::array<bool, kCount> valid{};

    template <typename T, std::size_t N>
    bool changed(Uniform key, const std::array<T, N>& value) {
      static_assert(sizeof(T) == sizeof(std::uint32_t) && N <= 9);
      const auto index = static_cast<std::size_t>(key);
      auto& previous = values[index];
      // Preserve the precise uploaded representation (including signed zero).
      constexpr auto bytes = N * sizeof(T);
      if (valid[index] && std::memcmp(previous.data(), value.data(), bytes) == 0) {
        return false;
      }
      std::memcpy(previous.data(), value.data(), bytes);
      valid[index] = true;
      return true;
    }

    void reset() noexcept { valid.fill(false); }
  };

  ShaderProgram m_program;
  mutable UniformCache m_uniforms;
  mutable int m_proofLastMode = -1; // diagnostic only for same-process arms
  GLint m_positionLocation = -1;
  GLint m_texCoordLocation = -1;
  GLint m_surfaceSizeLocation = -1;
  GLint m_rectLocation = -1;
  GLint m_tintLocation = -1;
  GLint m_opacityLocation = -1;
  GLint m_radiusLocation = -1;
  GLint m_borderColorLocation = -1;
  GLint m_borderWidthLocation = -1;
  GLint m_texSizeLocation = -1;
  GLint m_fitModeLocation = -1;
  GLint m_uvRectLocation = -1;
  GLint m_samplerLocation = -1;
  GLint m_transformLocation = -1;
  GLint m_monochromeLocation = -1;
  GLint m_alphaMaskLocation = -1;
  GLint m_scrimEnabledLocation = -1;
  GLint m_scrimDirectionLocation = -1;
  GLint m_scrimStopsLocation = -1;
  GLint m_scrimColor0Location = -1;
  GLint m_scrimColor1Location = -1;
  GLint m_scrimColor2Location = -1;
  GLint m_scrimColor3Location = -1;
  GLint m_premultipliedLocation = -1;
  GLint m_fadeLocation = -1;
  GLint m_fadeAxisLocation = -1;
};
