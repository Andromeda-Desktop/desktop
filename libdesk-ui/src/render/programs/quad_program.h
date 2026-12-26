#pragma once

#include "render/core/color.h"
#include "render/core/shader_program.h"
#include "render/core/texture_handle.h"
#include "render/programs/clip_space.h"

#include <GLES2/gl2.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// Draws many quads of one source in one call: glyphs, images and flat fills.
class QuadProgram {
public:
  // What a pixel is: alpha coverage times the vertex colour, premultiplied RGBA times the vertex alpha, straight RGBA
  // times the vertex colour, or the vertex colour alone.
  enum class Source : std::uint8_t { Coverage, Premultiplied, Straight, Color };

  static constexpr std::size_t kFloatsPerVertex = 8; // NDC x, y; u, v; premultiplied r, g, b, a

  // Appends quads: positions in surface pixels, x, y per vertex, 6 per quad.
  static void append(
      std::vector<float>& out, const ClipSpace& space, std::span<const float> positions,
      std::span<const float> texcoords, float opacity, const Color& tint
  );
  // Draws appended quads with the current GL state.
  void draw(TextureId texture, const std::vector<float>& vertices, Source source);
  // Experimental texture-switch batch: nine floats per vertex, final float is sampler slot.
  // False means no pixels were drawn; caller can replay its existing batches.
  bool drawMulti(std::span<const TextureId> textures, const std::vector<float>& vertices, Source source);
  void destroy();
  void abandon() noexcept;

private:
  struct Variant {
    ShaderProgram program;
    GLint position = -1;
    GLint texCoord = -1;
    GLint color = -1;
    GLint sampler = -1;
    GLint source = -1;
  };
  // Without a texture and with one, each without rounded clips and with them.
  std::array<Variant, 4> m_variants;
  Variant m_multi;
  GLint m_multiSlot = -1;
  std::array<GLint, 8> m_multiSamplers{};
  bool m_multiFailed = false;
};
