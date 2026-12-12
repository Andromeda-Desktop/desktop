#pragma once

#include "render/core/mat3.h"
#include "render/core/shader_program.h"

#include <GLES2/gl2.h>

struct FingerprintStyle;

// Draws an enrollment figure (FingerprintStyle::figure) as ellipse arcs (signed distance, antialiased): a fingerprint
// whorl, or the features of a face in a ring of scan dashes. Each arc fills from its start to its end and the arcs fill in turn (the
// print from its core outward; the scan ring, then the face), so progress 0..1 draws the figure part by part. Glow
// 0..1 haloes the filled arcs. The mouth of the face follows FingerprintStyle::smile, from a level line to a smile.
class FingerprintProgram {
public:
  FingerprintProgram() = default;
  ~FingerprintProgram() = default;

  FingerprintProgram(const FingerprintProgram&) = delete;
  FingerprintProgram& operator=(const FingerprintProgram&) = delete;

  void ensureInitialized();
  void destroy();
  void abandon() noexcept;

  void draw(
      float surfaceWidth, float surfaceHeight, float width, float height, const FingerprintStyle& style,
      const Mat3& transform = Mat3::identity()
  ) const;

private:
  ShaderProgram m_program;
  GLint m_positionLocation = -1;
  GLint m_surfaceSizeLocation = -1;
  GLint m_rectSizeLocation = -1;
  GLint m_trackLocation = -1;
  GLint m_fillLocation = -1;
  GLint m_strokeLocation = -1;
  GLint m_progressLocation = -1;
  GLint m_glowLocation = -1;
  GLint m_shapesLocation = -1;
  GLint m_spansLocation = -1;
  GLint m_segmentCountLocation = -1;
  GLint m_transformLocation = -1;
};
