#include "render/text/text_glyph_atlas.h"

#include "render/text/hinted_faces.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iterator>

namespace {
  // Two glyphs that both cover this much of a pixel show as a mark when drawn one over the other in a see-through colour;
  // the softer edges of letters that only touch do not.
  constexpr std::uint8_t kInkCoverage = 64;
} // namespace

std::size_t TextGlyphAtlas::KeyHash::operator()(const Key& k) const noexcept {
  std::size_t h = std::hash<std::uint64_t>{}(k.fontId);
  h ^= (static_cast<std::size_t>(k.glyph) << 2U | static_cast<std::size_t>(k.phase)) + 0x9e3779b97f4a7c15ULL + (h << 6U)
       + (h >> 2U);
  return h;
}

TextGlyphAtlas::~TextGlyphAtlas() { forgetGlyphs(); }

void TextGlyphAtlas::forgetGlyphs() {
  std::unordered_map<Key, Slot, KeyHash>{}.swap(m_glyphs);
  std::vector<bool>{}.swap(m_ink);
  std::vector<Shelf>{}.swap(m_shelves);
  std::vector<std::uint8_t>{}.swap(m_scratch);
  m_nextShelfY = 0;
  ++m_generation;
  reportSize();
}

void TextGlyphAtlas::clear(TextureManager* textures) {
  if (textures != nullptr && m_texture.id != 0) {
    textures->unload(m_texture);
  }
  m_texture = {};
  m_size = m_initialSize;
  forgetGlyphs();
}

void TextGlyphAtlas::abandon() noexcept {
  m_texture = {};
  m_size = m_initialSize;
  forgetGlyphs();
}

bool TextGlyphAtlas::place(int width, int height, int& x, int& y) {
  if (width > m_size || height > m_size) {
    return false;
  }
  // The lowest shelf that fits, wasting at most a quarter of its height.
  Shelf* best = nullptr;
  for (Shelf& shelf : m_shelves) {
    if (shelf.height >= height && shelf.height <= height + height / 4 + 2 && shelf.x + width <= m_size
        && (best == nullptr || shelf.height < best->height)) {
      best = &shelf;
    }
  }
  if (best == nullptr) {
    if (m_nextShelfY + height > m_size) {
      return false;
    }
    best = &m_shelves.emplace_back(Shelf{.y = m_nextShelfY, .height = height, .x = 0});
    m_nextShelfY += height;
  }
  x = best->x;
  y = best->y;
  best->x += width;
  return true;
}

bool TextGlyphAtlas::inkMeets(const Glyph& a, const Glyph& b, int dx, int dy) const noexcept {
  const int x0 = std::max(0, dx) + kPad;
  const int y0 = std::max(0, dy) + kPad;
  const int x1 = std::min<int>(a.width, dx + b.width) - kPad;
  const int y1 = std::min<int>(a.height, dy + b.height) - kPad;
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      const auto inA = static_cast<std::size_t>(y * a.width + x);
      const auto inB = static_cast<std::size_t>((y - dy) * b.width + x - dx);
      if (m_ink[a.ink + inA] && m_ink[b.ink + inB]) {
        return true;
      }
    }
  }
  return false;
}

void TextGlyphAtlas::drawWithCairo(
    cairo_scaled_font_t* font, cairo_glyph_t glyph, double x, double y, int width, int height
) {
  glyph.x = x;
  glyph.y = y;
  const bool rgba = m_format == TextureDataFormat::Rgba;
  cairo_surface_t* surface = cairo_image_surface_create(rgba ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_A8, width, height);
  cairo_t* cr = cairo_create(surface);
  cairo_set_scaled_font(cr, font);
  cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 1.0);
  cairo_show_glyphs(cr, &glyph, 1);
  cairo_destroy(cr);
  cairo_surface_flush(surface);
  const int stride = cairo_image_surface_get_stride(surface);
  const unsigned char* data = cairo_image_surface_get_data(surface);
  const int rowBytes = width * bytesPerTexel();
  m_scratch.resize(static_cast<std::size_t>(rowBytes) * static_cast<std::size_t>(height));
  for (int row = 0; row < height; ++row) {
    std::uint8_t* out = m_scratch.data() + static_cast<std::ptrdiff_t>(row) * rowBytes;
    std::copy_n(data + static_cast<std::ptrdiff_t>(row) * stride, rowBytes, out);
    if (rgba) {
      // Cairo ARGB32 is premultiplied BGRA in memory on little-endian.
      for (int i = 0; i < rowBytes; i += 4) {
        std::swap(out[i], out[i + 2]);
      }
    }
  }
  cairo_surface_destroy(surface);
}

const TextGlyphAtlas::Glyph*
TextGlyphAtlas::glyph(
    TextureManager& textures, PangoFont* source, cairo_scaled_font_t* font, std::uint32_t glyphIndex, int phase
) {
  const std::uint64_t fontId = scaledFontId(font);
  const Key key{.fontId = fontId, .glyph = glyphIndex, .phase = phase};
  if (auto it = m_glyphs.find(key); it != m_glyphs.end()) {
    return it->second.ink ? &it->second.glyph : nullptr;
  }
  if (m_texture.id == 0 || m_texture.generation != textures.generation()) {
    if (m_texture.id != 0) {
      forgetGlyphs();
    }
    // Zeroed, not createEmpty(): filtering at a glyph edge reads the texels between glyphs.
    const std::vector<std::uint8_t> zeros(static_cast<std::size_t>(m_size) * m_size * bytesPerTexel(), 0);
    m_texture = textures.loadFromPixels(zeros.data(), m_size, m_size, m_format, TextureFilter::Linear);
    if (m_texture.id == 0) {
      return nullptr;
    }
  }

  const double shift = static_cast<double>(phase) / kSubpixelSteps;
  cairo_glyph_t g{.index = glyphIndex, .x = 0.0, .y = 0.0};
  cairo_text_extents_t ext;
  cairo_scaled_font_glyph_extents(font, &g, 1, &ext);
  Slot slot;
  if (ext.width > 0.0 && ext.height > 0.0) {
    const int left = static_cast<int>(std::floor(ext.x_bearing + shift)) - kPad;
    const int top = static_cast<int>(std::floor(ext.y_bearing)) - kPad;
    const int width = static_cast<int>(std::ceil(ext.x_bearing + shift + ext.width)) + kPad - left;
    const int height = static_cast<int>(std::ceil(ext.y_bearing + ext.height)) + kPad - top;
    int x = 0;
    int y = 0;
    if (!place(width + kPad, height + kPad, x, y)) {
      if (m_glyphs.empty() && m_size >= m_maxSize) {
        return nullptr;
      }
      // Full: start over at the next size up. Entries holding quads of the old page see the new generation and rebuild.
      const int nextSize = std::min(m_size * 2, m_maxSize);
      clear(&textures);
      m_size = nextSize;
      return glyph(textures, source, font, glyphIndex, phase);
    }
    const bool rgba = m_format == TextureDataFormat::Rgba;
    if (const auto own = rgba ? std::nullopt : HintedFaces::shared().draw(source, font, glyphIndex, shift)) {
      m_scratch.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
      const int firstColumn = std::max(0, left - own->left);
      const int endColumn = std::min(own->width, left + width - own->left);
      for (int row = std::max(0, top - own->top); row < std::min(own->height, top + height - own->top); ++row) {
        const std::uint8_t* in = own->pixels + static_cast<std::ptrdiff_t>(row) * own->pitch;
        std::uint8_t* out = m_scratch.data() + static_cast<std::ptrdiff_t>(own->top + row - top) * width;
        for (int column = firstColumn; column < endColumn; ++column) {
          out[own->left + column - left] = in[column];
        }
      }
    } else {
      drawWithCairo(font, g, shift - left, -top, width, height);
    }
    textures.updateSubImage(m_texture, m_scratch.data(), x, y, width, height, m_format);
    const auto inkStart = static_cast<std::uint32_t>(m_ink.size());
    if (!rgba) {
      std::ranges::transform(m_scratch, std::back_inserter(m_ink), [](std::uint8_t c) { return c >= kInkCoverage; });
    }
    slot.ink = true;
    slot.glyph = Glyph{
        .x = static_cast<std::uint16_t>(x),
        .y = static_cast<std::uint16_t>(y),
        .width = static_cast<std::uint16_t>(width),
        .height = static_cast<std::uint16_t>(height),
        .left = static_cast<std::int16_t>(left),
        .top = static_cast<std::int16_t>(top),
        .ink = inkStart,
    };
  }
  auto [it, inserted] = m_glyphs.emplace(key, slot);
  reportSize();
  return it->second.ink ? &it->second.glyph : nullptr;
}
