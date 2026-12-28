#pragma once

#include "render/core/texture_handle.h"
#include "util/bounded_cache.h"

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class TextureManager;

// A glyph atlas for a monospace cell grid: FreeType rasterizes each (codepoint, face) once into one premultiplied
// RGBA bitmap and its texture, shared by every grid with the same font. Coverage glyphs are stored as white (a, a, a, a) and take the text colour; colour glyphs (emoji) keep
// their own and are scaled to fit two cells. Glyphs missing from the font come from a fontconfig fallback face.
// A glyph keeps its place for the life of the atlas; a full atlas takes no more. Main thread only.
class TerminalGlyphAtlas {
public:
  enum class Face : std::uint8_t { Regular, Bold, Italic, BoldItalic, Medium }; // type.mono weight, +200, italic, +200 italic, +100

  // Device pixels. Bearings put the bitmap relative to the cell's left edge and baseline.
  struct Glyph {
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::int16_t left = 0;
    std::int16_t top = 0;
    bool color = false; // draw with a white vertex colour, not the text colour
  };

  // The atlas in use for this font, or a new one when there is none with room. family: a fontconfig family list
  // ("Fira Code,monospace"). Sizes are device pixels. Null when no face loads.
  static std::shared_ptr<TerminalGlyphAtlas> shared(const std::string& family, float pixelSize, float lineHeight);
  // shared() for this atlas's font: the grid that finds this one full takes it and draws its rows from there.
  [[nodiscard]] std::shared_ptr<TerminalGlyphAtlas> successor() const { return shared(m_family, m_pixelSize, m_lineHeight); }
  ~TerminalGlyphAtlas();
  TerminalGlyphAtlas(const TerminalGlyphAtlas&) = delete;
  TerminalGlyphAtlas& operator=(const TerminalGlyphAtlas&) = delete;

  // Rasterizes on first use. Null for a glyph with no ink (space), no font that has it or no room. scale (1/64 steps, up to
  // 16) sizes the glyph and its bearings to a cell that many times larger.
  const Glyph* glyph(char32_t codepoint, Face face, float scale = 1.0F);

  // Shapes `run` with the face's own font (its calt and liga features). out[i] is the font glyph to draw in cell i
  // through shapedGlyph(), kCodepoint when cell i draws its codepoint with glyph(), or kCovered when a glyph of an
  // earlier cell spans it. out.size() == run.size().
  static constexpr std::uint32_t kCodepoint = 0;
  static constexpr std::uint32_t kCovered = 0xFFFFFFFF;
  void shape(std::span<const char32_t> run, Face face, std::span<std::uint32_t> out);
  const Glyph* shapedGlyph(std::uint32_t glyphIndex, Face face, float scale = 1.0F);

  [[nodiscard]] int cellWidth() const noexcept { return m_cellWidth; }
  [[nodiscard]] int cellHeight() const noexcept { return m_cellHeight; }
  [[nodiscard]] int baseline() const noexcept { return m_baseline; }
  // Font ascender and descender from the cell top, in pixels.
  [[nodiscard]] int glyphTop() const noexcept { return m_glyphTop; }
  [[nodiscard]] int glyphBottom() const noexcept { return m_glyphBottom; }
  [[nodiscard]] int underlinePosition() const noexcept { return m_underlinePosition; }
  [[nodiscard]] int strokeThickness() const noexcept { return m_strokeThickness; }

  // Texels around (kWhiteTexel, kWhiteTexel) are opaque white: a plain rect draws from there with the glyphs.
  static constexpr int kWhiteTexel = 1;

  // A glyph found no room.
  [[nodiscard]] bool full() const noexcept { return m_full; }

  // Brings the texture up to date, with the render context current. True when the texture is new.
  bool commit(TextureManager& textures);
  [[nodiscard]] bool commitPending() const noexcept;
  // The last commit could not send its texels; they wait for the next one.
  [[nodiscard]] bool uploadFailed() const noexcept { return m_uploadFailed; }
  [[nodiscard]] TextureManager* textures() const noexcept { return m_textures; }
  [[nodiscard]] const TextureHandle& texture() const noexcept { return m_texture; }

private:
  TerminalGlyphAtlas();
  bool load(const std::string& family, float pixelSize, float lineHeight);
  struct FontFace;
  struct Fallbacks;
  struct FreeDeleter {
    void operator()(std::uint8_t* p) const noexcept { std::free(p); }
  };
  static constexpr std::uint16_t kScaleUnit = 64;
  static constexpr char32_t kGlyphIndexBit = 0x80000000; // Key::codepoint holds a font glyph index (shapedGlyph)
  struct Key {
    char32_t codepoint;
    Face face;
    std::uint16_t scale = kScaleUnit;
    bool operator==(const Key&) const = default;
  };
  struct KeyHash {
    std::size_t operator()(const Key& k) const noexcept {
      return (std::size_t(k.scale) << 40) | (std::size_t(k.codepoint) << 3) | std::size_t(k.face);
    }
  };

  static constexpr int kWidth = 1024; // RGBA, 4 bytes per pixel
  static constexpr int kMaxHeight = 4096;

  FontFace* faceFor(Face face);
  // The first of fontconfig's fonts for this style that has the codepoint.
  FontFace* fallbackFor(Face face, char32_t codepoint, bool color);
  // boldMissing: the family has no bold file for a bold style.
  FontFace* openFace(const std::string& file, int index, bool boldMissing, Face face);
  bool place(int width, int height, int& x, int& y);
  // Loads glyph `index` of `font` and places it; caches a miss.
  const Glyph* rasterize(const Key& key, FontFace* font, unsigned index);
  const Glyph* sprite(const Key& key, const std::vector<std::uint8_t>& alpha, int width, int height, int baseline);
  static std::unique_ptr<std::uint8_t, FreeDeleter> allocatePixels(int height);

  std::string m_family;
  float m_pixelSize = 0.0F;
  float m_lineHeight = 0.0F;
  struct Library;
  std::unique_ptr<Library> m_library;
  std::unordered_map<std::string, std::unique_ptr<FontFace>> m_faces; // by "file#index"
  FontFace* m_primary[5] = {};
  std::unique_ptr<Fallbacks> m_fallbacks[5][2]; // by Face, then colour fonts first; made on first use
  std::unordered_map<Key, Glyph, KeyHash> m_glyphs;
  std::unordered_set<Key, KeyHash> m_missing;

  int m_cellWidth = 0;
  int m_cellHeight = 0;
  int m_baseline = 0;
  int m_glyphTop = 0;
  int m_glyphBottom = 0;
  int m_underlinePosition = 0;
  int m_strokeThickness = 1;

  // calloc: rows no glyph has reached stay untouched pages, so they take no RAM.
  std::unique_ptr<std::uint8_t, FreeDeleter> m_pixels;
  int m_height = 0;
  int m_shelfX = 0;
  int m_shelfY = 0;
  int m_shelfHeight = 0;
  bool m_full = false;
  // Rows [m_dirtyTop, m_dirtyBottom) are newer than the texture; empty when m_dirtyTop >= m_dirtyBottom.
  int m_dirtyTop = 0;
  int m_dirtyBottom = 0;
  bool m_uploadFailed = false;
  TextureManager* m_textures = nullptr;
  TextureHandle m_texture;
  // Listed with the caches: the page rows and, once sent, their texture. Kept while hidden and locked; freed with the
  // last grid.
  ReportedCache m_report{"glyphs.terminal", std::size_t{2} * 4 * kWidth * kMaxHeight};
  void reportSize() noexcept;
};
