#pragma once

#include "render/core/texture_manager.h"

#include <cairo.h>
#include <cstdint>
#include <unordered_map>
#include <vector>

// Glyphs of UI text: each (scaled font, glyph, x subpixel phase) is rasterized once by Cairo into one texture page,
// and labels draw quads from it. An Alpha page holds coverage tinted in the shader; an Rgba page holds premultiplied
// colour glyphs (emoji). A full page is cleared (generation() changes).
class TextGlyphAtlas {
public:
  static constexpr int kSubpixelSteps = 4; // x phases per pixel, as Cairo's image backend places glyphs

  // Device pixels. left/top place the bitmap relative to the pen position on the baseline (y down).
  struct Glyph {
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::int16_t left = 0;
    std::int16_t top = 0;
    std::uint16_t page = 0;
  };

  explicit TextGlyphAtlas(TextureDataFormat format, int size);
  ~TextGlyphAtlas();
  TextGlyphAtlas(const TextGlyphAtlas&) = delete;
  TextGlyphAtlas& operator=(const TextGlyphAtlas&) = delete;

  // Rasterizes and uploads on first use. Null for a glyph without ink, or when the page cannot be made.
  const Glyph* glyph(TextureManager& textures, cairo_scaled_font_t* font, std::uint32_t glyphIndex, int phase, bool* failed = nullptr);
  [[nodiscard]] TextureId texture(std::uint16_t page = 0) const noexcept {
    return page == 0 ? m_texture.id : page <= m_extraPages.size() ? m_extraPages[page - 1].texture.id : TextureId{};
  }
  [[nodiscard]] std::uint64_t generation() const noexcept { return m_generation; }
  [[nodiscard]] std::uint64_t contentGeneration() const noexcept { return m_contentGeneration; }
  [[nodiscard]] int size(std::uint16_t page = 0) const noexcept {
    return page == 0 ? m_size : page <= m_extraPages.size() ? m_extraPages[page - 1].texture.width : 0;
  }
  [[nodiscard]] int pageHeight(std::uint16_t page = 0) const noexcept {
    return page == 0 ? m_size : page <= m_extraPages.size() ? m_extraPages[page - 1].texture.height : 0;
  }
  // Frees the page (GPU context current). abandon() forgets it after the context was lost.
  void clear(TextureManager* textures);
  void abandon() noexcept;

private:
  struct Key {
    cairo_scaled_font_t* font;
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
  struct ExtraPage {
    TextureHandle texture;
    std::vector<Shelf> shelves;
    int nextShelfY = 0;
  };
  struct Slot {
    Glyph glyph;
    bool ink = false;
  };

  [[nodiscard]] int bytesPerTexel() const noexcept { return m_format == TextureDataFormat::Rgba ? 4 : 1; }
  // False when the page is full.
  bool place(int width, int height, int& x, int& y);
  bool placeIn(std::vector<Shelf>& shelves, int& nextY, int pageWidth, int pageHeight, int width, int height, int& x, int& y);
  bool placePaged(TextureManager& textures, int width, int height, int& x, int& y, std::uint16_t& page);
  bool paged() const noexcept;
  void forgetGlyphs();
  bool growPreserving(TextureManager& textures);

  TextureDataFormat m_format;
  int m_size;
  int m_maxSize;
  TextureHandle m_texture;
  std::unordered_map<Key, Slot, KeyHash> m_glyphs; // each key holds a reference on its scaled font
  std::vector<Shelf> m_shelves;
  std::vector<ExtraPage> m_extraPages;
  int m_nextShelfY = 0;
  std::uint64_t m_generation = 1;
  std::uint64_t m_contentGeneration = 1;
  std::vector<std::uint8_t> m_scratch;
  std::vector<std::uint8_t> m_growthPixels; // proof-only small-page CPU mirror, released at growth
};
