#pragma once

#include "render/core/damage_region.h"
#include "render/core/mat3.h"
#include "render/core/shader_program.h"
#include "render/programs/clip_space.h"

#include <GLES2/gl2.h>
#include <array>
#include <optional>
#include <vector>

struct RoundedRectStyle;

class RectProgram {
public:
  RectProgram() = default;
  ~RectProgram() = default;

  RectProgram(const RectProgram&) = delete;
  RectProgram& operator=(const RectProgram&) = delete;

  // Each program compiles on first use: a frame of only batchable rects never builds the full one.
  void ensureInitialized();
  void ensureBatchInitialized();
  void destroy();
  void abandon() noexcept;

  void draw(
      float surfaceWidth, float surfaceHeight, float width, float height, const RoundedRectStyle& style,
      const Mat3& transform = Mat3::identity()
  ) const;

  // Simple rects (solid fill, convex corners, no dash or shadow) can merge into one draw.
  [[nodiscard]] static bool batchable(const RoundedRectStyle& style) noexcept;
  // Whether anything of the rect shows, and how far a batchable one reaches past its box.
  [[nodiscard]] static bool paints(float width, float height, const RoundedRectStyle& style) noexcept;
  [[nodiscard]] static float batchPadding(const RoundedRectStyle& style) noexcept;
  // Whether a batchable rect is its fill and nothing else (no corners, border or soft edge), and the part of any other
  // that is, where it is worth drawing apart (in the rect's own units).
  [[nodiscard]] static bool isBare(const RoundedRectStyle& style) noexcept;
  [[nodiscard]] static std::optional<DamageRect>
  interior(float width, float height, const RoundedRectStyle& style) noexcept;
  // Appends the vertices of one batchable rect, leaving `without` out and only as far as it lies `inside` (both in the
  // rect's own units); drawBatched() draws them all with the current GL state.
  static void appendBatched(
      std::vector<float>& out, const ClipSpace& space, float width, float height, const RoundedRectStyle& style,
      const Mat3& transform, const std::optional<DamageRect>& without = std::nullopt,
      const std::optional<DamageRect>& inside = std::nullopt
  );
  void drawBatched(const std::vector<float>& vertices) const;

private:
  ShaderProgram m_program;
  struct BatchProgram {
    ShaderProgram program;
    std::array<GLint, 6> attributes{};
  };
  // Without clips and with them: most frames have no rounded clip open.
  std::array<BatchProgram, 2> m_batchPrograms;
  GLint m_positionLocation = -1;
  GLint m_surfaceSizeLocation = -1;
  GLint m_quadSizeLocation = -1;
  GLint m_rectOriginLocation = -1;
  GLint m_rectSizeLocation = -1;
  GLint m_colorLocation = -1;
  GLint m_borderColorLocation = -1;
  GLint m_fillModeLocation = -1;
  GLint m_gradientDirectionLocation = -1;
  GLint m_gradientStopsLocation = -1;
  GLint m_gradientColor0Location = -1;
  GLint m_gradientColor1Location = -1;
  GLint m_gradientColor2Location = -1;
  GLint m_gradientColor3Location = -1;
  GLint m_cornerShapesLocation = -1;
  GLint m_logicalInsetLocation = -1;
  GLint m_radiiLocation = -1;
  GLint m_softnessLocation = -1;
  GLint m_noAaLocation = -1;
  GLint m_invertFillLocation = -1;
  GLint m_borderWidthLocation = -1;
  GLint m_borderDashLocation = -1;
  GLint m_outerShadowLocation = -1;
  GLint m_shadowCutoutOffsetLocation = -1;
  GLint m_shadowExclusionLocation = -1;
  GLint m_shadowExclusionOffsetLocation = -1;
  GLint m_shadowExclusionSizeLocation = -1;
  GLint m_shadowExclusionCornerShapesLocation = -1;
  GLint m_shadowExclusionLogicalInsetLocation = -1;
  GLint m_shadowExclusionRadiiLocation = -1;
  GLint m_transformLocation = -1;
};
