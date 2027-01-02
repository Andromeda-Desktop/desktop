#pragma once

#include <cairo.h>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

using PangoFont = struct _PangoFont;

// The number a scaled font is known by: unlike its address, never given to another one.
std::uint64_t scaledFontId(cairo_scaled_font_t* font) noexcept;

// Draws glyphs of variable fonts, pixel for pixel as Cairo does, with an open face for each weight and optical size.
// Cairo has one face for the whole file, and FreeType throws its hinting tables away with every change of the axes: about
// 3 ms for each change, where labels of different sizes take turns.
class HintedFaces {
public:
  // Coverage, a byte per pixel; left/top from the pen position on the baseline, y down. Good until the next draw().
  struct Bitmap {
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
    int pitch = 0;
    const std::uint8_t* pixels = nullptr;
  };

  // The process's own. A child keeps what its zygote warmed.
  static HintedFaces& shared();

  HintedFaces();
  ~HintedFaces();
  HintedFaces(const HintedFaces&) = delete;
  HintedFaces& operator=(const HintedFaces&) = delete;

  // `shift` moves the glyph right, in pixels. Nothing for a font that Cairo has to draw.
  std::optional<Bitmap> draw(PangoFont* font, cairo_scaled_font_t* scaled, std::uint32_t glyph, double shift);
  // Opens the face and computes its tables; it stays open until its file changes.
  void warm(PangoFont* font, cairo_scaled_font_t* scaled);
  void closeUnusedBefore(std::chrono::steady_clock::time_point cutoff);
  // For a refresh of Pango's fonts: closes the faces, warmed ones too, whose file is not the one they opened.
  void fontsChanged();
  [[nodiscard]] std::size_t size() const noexcept { return m_faces.size(); }
  // Of all faces together.
  [[nodiscard]] std::size_t openSizes() const noexcept;

private:
  struct Face;
  struct Library;
  using Shape = std::tuple<std::string, int, std::vector<long>>; // file, index, axes in 16.16
  struct Use {
    Face* face = nullptr; // null: Cairo draws it
    long width = 0;       // 26.6
    long height = 0;
  };

  Use use(PangoFont* font, cairo_scaled_font_t* scaled);
  Use find(PangoFont* font, cairo_scaled_font_t* scaled);
  void makeRoom();
  void close(Face* face);

  std::unique_ptr<Library> m_library; // after m_faces is gone
  std::map<Shape, std::unique_ptr<Face>> m_faces;
  std::unordered_map<std::uint64_t, Use> m_uses; // by scaledFontId
};
