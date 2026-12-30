#pragma once

#include "render/core/damage_region.h"
#include "render/core/texture_handle.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// Queued draws of one frame, grouped so that few GL calls draw many of them. A draw joins an earlier batch of its kind
// when no batch queued after that one lies under it, so the picture is the same as drawing one by one.
class DrawBatches {
public:
  enum class Kind : std::uint8_t {
    Rects,
    Coverage,      // alpha texture times the vertex colour
    Premultiplied, // premultiplied RGBA texture times the vertex alpha
    Straight,      // straight alpha RGBA texture times the vertex colour
    Color,         // the vertex colour, one upright quad on whole pixels per draw
    Opaque,        // the same, and it hides what is under it
  };

  // Surface pixels: a draw touches `box` but nothing inside `hole` (an empty hole holds nothing).
  struct Area {
    DamageRect box;
    DamageRect hole;
  };

  struct Batch {
    Kind kind = Kind::Rects;
    TextureId texture;
    std::vector<float> vertices;
    std::vector<Area> areas; // one per draw
    DamageRect bounds;       // around all boxes
  };

  // The vertices a draw over `area` appends to.
  [[nodiscard]] std::vector<float>& add(Kind kind, TextureId texture, const Area& area);
  // How many batches, from the first, have to reach the screen before a draw over `area`.
  [[nodiscard]] std::size_t countUnder(const DamageRect& area) const noexcept;
  [[nodiscard]] bool uses(TextureId texture) const noexcept;

  [[nodiscard]] std::span<const Batch> batches() const noexcept { return {m_batches.data(), m_count}; }
  [[nodiscard]] bool full() const noexcept { return m_count >= kMaxBatches; }
  // Cuts out of the fills in the first `count` batches what an opaque fill after them hides, and forgets batches that
  // are hidden whole. Returns the batches left of those `count`.
  std::size_t cutHidden(std::size_t count);
  // Forgets the first `count` batches.
  void drop(std::size_t count);
  void clear() { drop(m_count); }
  // Releases retained scratch/batch buffers when no draws are queued.
  void releaseMemory() noexcept;

private:
  struct Part {
    DamageRect box;
    std::size_t draw = 0;
  };
  void cutFills(Batch& batch);
  void addCover(const DamageRect& box);

  // Past these a longer search costs more than the draw call it saves.
  static constexpr std::size_t kMaxBatches = 48;
  static constexpr std::size_t kLookback = 12;
  static constexpr std::size_t kMaxAreas = 256;
  // A smaller hidden part costs more vertices than the pixels it saves.
  static constexpr float kMinHidden = 4096.0F;
  static constexpr std::size_t kMaxCovers = 12;

  std::vector<Batch> m_batches; // the first m_count are queued; the rest keep their memory for the next draws
  std::size_t m_count = 0;
  std::vector<DamageRect> m_covers; // the opaque fills after the batch being cut
  std::vector<Part> m_parts;
  std::vector<float> m_cutVertices;
};
