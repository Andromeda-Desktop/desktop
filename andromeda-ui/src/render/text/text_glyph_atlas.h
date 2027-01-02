#pragma once

#include "render/core/texture_manager.h"
#include "util/bounded_cache.h"

#include <cairo.h>
#include <cstdint>
#include <unordered_map>
#include <vector>

using PangoFont = struct _PangoFont;

// Glyphs of UI text: each (scaled font, glyph, x subpixel phase) is rasterized once into one texture page,
// and labels draw quads from it. An Alpha page holds coverage tinted in the shader; an Rgba page holds premultiplied
// colour glyphs (emoji). A full page is cleared (generation() changes).
class TextGlyphAtlas {
public:
  static constexpr int kPad = 1; // empty texels around each glyph, so linear filtering never reads a neighbour
  static constexpr int kSubpixelSteps = 4; // x phases per pixel, as Cairo's image backend places glyphs

  // Device pixels. left/top place the bitmap relative to the pen position on the baseline (y down).
  struct Glyph {
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::int16_t left = 0;
    std::int16_t top = 0;
    std::uint32_t ink = 0; // where its inked() bits start (Alpha pages)
  };

  // The page is `size` texels square. When it is full it starts over at twice that, up to `maxSize`. It is listed under
  // `name` with the caches.
  TextGlyphAtlas(CacheName name, TextureDataFormat format, int size, int maxSize)
      : m_format(format), m_initialSize(size), m_size(size), m_maxSize(maxSize),
        m_report(name, static_cast<std::size_t>(maxSize) * static_cast<std::size_t>(maxSize)
                           * static_cast<std::size_t>(bytesPerTexel())) {}
  ~TextGlyphAtlas();
  TextGlyphAtlas(const TextGlyphAtlas&) = delete;
  TextGlyphAtlas& operator=(const TextGlyphAtlas&) = delete;

  // Rasterizes and uploads on first use; `source` is the font that `font` belongs to. Null for a glyph without ink, or when the page cannot be made.
  const Glyph* 
  glyph(TextureManager& textures, PangoFont* source, cairo_scaled_font_t* font, std::uint32_t glyphIndex, int phase);
  // Whether `b`, placed (dx, dy) device pixels from `a`, puts ink on ink of `a`. Alpha pages only.
  [[nodiscard]] bool overlap(const Glyph& a, const Glyph& b, int dx, int dy) const noexcept {
    // Most letters stand clear of the one before.
    return dx < a.width - 2 * kPad && dx + b.width > 2 * kPad && dy < a.height - 2 * kPad && dy + b.height > 2 * kPad
        && inkMeets(a, b, dx, dy);
  }
  [[nodiscard]] TextureId texture() const noexcept { return m_texture.id; }
  [[nodiscard]] std::uint64_t generation() const noexcept { return m_generation; }
  [[nodiscard]] int size() const noexcept { return m_size; }
  // Frees the page (GPU context current). abandon() forgets it after the context was lost.
  void clear(TextureManager* textures);
  void abandon() noexcept;

private:
  struct Key {
    std::uint64_t fontId;
    std::uint32_t glyph;
    int phase;
    bool operator==(const Key&) const noexcept = default;
  };
  struct KeyHash {
    std::size_t operator()(const Key& k) const noexcept;
  };
  struct Shelf {
    int y = 0;
    int height = 0;
    int x = 0;
  };
  struct Slot {
    Glyph glyph;
    bool ink = false;
  };

  [[nodiscard]] int bytesPerTexel() const noexcept { return m_format == TextureDataFormat::Rgba ? 4 : 1; }
  [[nodiscard]] bool inkMeets(const Glyph& a, const Glyph& b, int dx, int dy) const noexcept;
  // False when the page is full.
  bool place(int width, int height, int& x, int& y);
  void forgetGlyphs();
  // Into m_scratch, with the glyph's pen position at (x, y).
  void drawWithCairo(cairo_scaled_font_t* font, cairo_glyph_t glyph, double x, double y, int width, int height);
  // The page's texture; the ink bits and the slots beside it are small.
  void reportSize() noexcept {
    m_report.report(m_glyphs.size(), m_texture.id == 0 ? 0 : static_cast<std::size_t>(m_size)
                                         * static_cast<std::size_t>(m_size) * static_cast<std::size_t>(bytesPerTexel()));
  }

  TextureDataFormat m_format;
  int m_initialSize;
  int m_size;
  int m_maxSize;
  TextureHandle m_texture;
  std::unordered_map<Key, Slot, KeyHash> m_glyphs;
  std::vector<Shelf> m_shelves;
  int m_nextShelfY = 0;
  std::uint64_t m_generation = 1;
  std::vector<std::uint8_t> m_scratch;
  std::vector<bool> m_ink; // Alpha pages: a bit per texel of every glyph, set where it covers a good part of the pixel
  ReportedCache m_report;
};
