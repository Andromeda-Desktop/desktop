#include "render/text/terminal_glyph_atlas.h"
#include "render/text/terminal_sprites.h"

#include "design_tokens.h"
#include "render/core/texture_manager.h"

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H
#include <hb-ft.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <new>
#include <optional>

struct TerminalGlyphAtlas::Library {
  FT_Library ft = nullptr;
  ~Library() {
    if (ft != nullptr) {
      FT_Done_FreeType(ft);
    }
  }
};

struct TerminalGlyphAtlas::FontFace {
  FT_Face face = nullptr;
  bool color = false; // bitmap colour font (CBDT/sbix): rendered as BGRA, scaled to the cell
  bool embolden = false;
  bool oblique = false;
  hb_font_t* shaper = nullptr; // made on first shape()
  ~FontFace() {
    if (shaper != nullptr) {
      hb_font_destroy(shaper);
    }
    if (face != nullptr) {
      FT_Done_Face(face);
    }
  }
};

namespace {

  constexpr int kInitialHeight = 256;
  constexpr int kPadding = 1;
  constexpr std::size_t kBytesPerPixel = 4;

  struct FontMatch {
    std::string file;
    int index = 0;
    bool embolden = false; // fontconfig asks for synthetic bold: the family has no bold file
  };

  struct PatternDeleter {
    void operator()(FcPattern* pattern) const noexcept { FcPatternDestroy(pattern); }
  };
  using Pattern = std::unique_ptr<FcPattern, PatternDeleter>;

  // color asks for a colour font (emoji); otherwise colour fonts come last.
  Pattern fontPattern(const std::string& family, int weight, bool italic, bool color) {
    Pattern pattern(FcNameParse(reinterpret_cast<const FcChar8*>(family.c_str())));
    if (pattern != nullptr) {
      FcPatternAddInteger(pattern.get(), FC_WEIGHT, weight);
      FcPatternAddInteger(pattern.get(), FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
      FcPatternAddBool(pattern.get(), FC_COLOR, color ? FcTrue : FcFalse);
      FcConfigSubstitute(nullptr, pattern.get(), FcMatchPattern);
      FcDefaultSubstitute(pattern.get());
    }
    return pattern;
  }

  std::optional<FontMatch> fontMatch(FcPattern* font) {
    FcChar8* file = nullptr;
    if (font == nullptr || FcPatternGetString(font, FC_FILE, 0, &file) != FcResultMatch) {
      return std::nullopt;
    }
    FontMatch out{.file = reinterpret_cast<const char*>(file)};
    FcPatternGetInteger(font, FC_INDEX, 0, &out.index);
    FcBool embolden = FcFalse;
    FcPatternGetBool(font, FC_EMBOLDEN, 0, &embolden);
    out.embolden = embolden == FcTrue;
    return out;
  }

  bool isBold(TerminalGlyphAtlas::Face face) {
    return face == TerminalGlyphAtlas::Face::Bold || face == TerminalGlyphAtlas::Face::BoldItalic;
  }

  bool isItalic(TerminalGlyphAtlas::Face face) {
    return face == TerminalGlyphAtlas::Face::Italic || face == TerminalGlyphAtlas::Face::BoldItalic;
  }

  int fromFixed(FT_Pos value) { return static_cast<int>((value + 32) >> 6); }

} // namespace

// Fonts in fontconfig's order of preference, without those that add no character to the ones before them.
struct TerminalGlyphAtlas::Fallbacks {
  Pattern pattern;
  FcFontSet* fonts = nullptr;
  ~Fallbacks() {
    if (fonts != nullptr) {
      FcFontSetDestroy(fonts);
    }
  }
};

TerminalGlyphAtlas::TerminalGlyphAtlas() : m_library(std::make_unique<Library>()) {
  FT_Init_FreeType(&m_library->ft);
}

TerminalGlyphAtlas::~TerminalGlyphAtlas() {
  if (m_textures != nullptr) {
    m_textures->unload(m_texture);
  }
}

std::shared_ptr<TerminalGlyphAtlas> TerminalGlyphAtlas::shared(const std::string& family, float pixelSize, float lineHeight) {
  static std::vector<std::weak_ptr<TerminalGlyphAtlas>> atlases;
  std::erase_if(atlases, [](const auto& atlas) { return atlas.expired(); });
  for (const auto& weak : atlases) {
    if (auto atlas = weak.lock(); atlas->m_family == family && atlas->m_pixelSize == pixelSize
                                  && atlas->m_lineHeight == lineHeight && !atlas->m_full) {
      return atlas;
    }
  }
  std::shared_ptr<TerminalGlyphAtlas> atlas(new TerminalGlyphAtlas);
  if (!atlas->load(family, pixelSize, lineHeight)) {
    return nullptr;
  }
  atlases.push_back(atlas);
  return atlas;
}

bool TerminalGlyphAtlas::load(const std::string& family, float pixelSize, float lineHeight) {
  if (m_library->ft == nullptr) {
    return false;
  }
  m_family = family;
  m_pixelSize = pixelSize;
  m_lineHeight = lineHeight;
  m_height = kInitialHeight;
  m_pixels = allocatePixels(m_height);
  constexpr int kWhiteSize = 2 * kWhiteTexel;
  int x = 0;
  int y = 0;
  place(kWhiteSize + kPadding, kWhiteSize + kPadding, x, y); // an empty atlas: always at (0, 0)
  for (int row = 0; row < kWhiteSize; ++row) {
    std::memset(m_pixels.get() + static_cast<std::size_t>(row) * kWidth * kBytesPerPixel, 0xFF, kWhiteSize * kBytesPerPixel);
  }

  FontFace* regular = faceFor(Face::Regular);
  if (regular == nullptr) {
    return false;
  }
  FT_Face face = regular->face;
  m_cellWidth = 1;
  if (FT_Load_Char(face, 'M', FT_LOAD_TARGET_LIGHT) == 0) {
    m_cellWidth = std::max(1, fromFixed(face->glyph->advance.x));
  }
  const int ascender = fromFixed(face->size->metrics.ascender);
  const int descender = fromFixed(face->size->metrics.descender);
  m_cellHeight = std::max(static_cast<int>(std::lround(lineHeight)), ascender - descender);
  m_baseline = (m_cellHeight - (ascender - descender)) / 2 + ascender;
  m_glyphTop = m_baseline - ascender;
  m_glyphBottom = m_baseline - descender;
  const FT_Fixed yScale = face->size->metrics.y_scale;
  m_strokeThickness = std::max(1, fromFixed(FT_MulFix(face->underline_thickness, yScale)));
  m_underlinePosition =
      std::min(m_cellHeight - m_strokeThickness, m_baseline + std::max(1, fromFixed(-FT_MulFix(face->underline_position, yScale))));
  return true;
}

TerminalGlyphAtlas::FontFace* TerminalGlyphAtlas::openFace(const std::string& file, int index, bool boldMissing, Face face) {
  // A family without the style gets FreeType's synthetic bold or slant.
  const bool embolden = isBold(face) && boldMissing;
  const bool oblique = isItalic(face);
  const std::string key = std::format("{}#{}#{}{}", file, index, embolden ? 'b' : '-', oblique ? 'i' : '-');
  if (auto it = m_faces.find(key); it != m_faces.end()) {
    return it->second.get();
  }
  auto font = std::make_unique<FontFace>();
  const bool opened = FT_New_Face(m_library->ft, file.c_str(), index, &font->face) == 0;
  bool sized = false;
  if (opened && FT_IS_SCALABLE(font->face)) {
    sized = FT_Set_Pixel_Sizes(font->face, 0, static_cast<FT_UInt>(std::lround(m_pixelSize))) == 0;
  } else if (opened && FT_HAS_COLOR(font->face) && font->face->num_fixed_sizes > 0) {
    // A bitmap emoji font: the smallest strike at least the cell height, else the largest; glyph() scales it down.
    int best = 0;
    for (int i = 1; i < font->face->num_fixed_sizes; ++i) {
      const int h = font->face->available_sizes[i].height;
      const int bestH = font->face->available_sizes[best].height;
      if ((bestH < m_cellHeight && h > bestH) || (h >= m_cellHeight && h < bestH)) {
        best = i;
      }
    }
    sized = FT_Select_Size(font->face, best) == 0;
    font->color = sized;
  }
  if (!sized) {
    font.reset();
  } else {
    font->embolden = embolden;
    // fontconfig reports a synthetic slant for a roman file; the face's own flag tells the truth.
    font->oblique = oblique && (font->face->style_flags & FT_STYLE_FLAG_ITALIC) == 0;
  }
  FontFace* raw = font.get();
  m_faces.emplace(key, std::move(font));
  return raw;
}

namespace {

  Pattern facePattern(const std::string& family, TerminalGlyphAtlas::Face face, bool color) {
    // Medium and bold sit 100 and 200 above the type.mono weight (CSS scale), so a theme moves all three together.
    const int css = Tokens::typeMono.weight + (isBold(face) ? 200 : face == TerminalGlyphAtlas::Face::Medium ? 100 : 0);
    return fontPattern(family, FcWeightFromOpenType(css), isItalic(face), color);
  }

} // namespace

TerminalGlyphAtlas::FontFace* TerminalGlyphAtlas::faceFor(Face face) {
  FontFace*& primary = m_primary[static_cast<int>(face)];
  if (primary == nullptr) {
    const Pattern pattern = facePattern(m_family, face, false);
    FcResult result = FcResultNoMatch;
    const Pattern font(pattern != nullptr ? FcFontMatch(nullptr, pattern.get(), &result) : nullptr);
    if (const auto match = fontMatch(font.get())) {
      primary = openFace(match->file, match->index, match->embolden, face);
    }
  }
  return primary;
}

TerminalGlyphAtlas::FontFace* TerminalGlyphAtlas::fallbackFor(Face face, char32_t codepoint, bool color) {
  auto& fallbacks = m_fallbacks[static_cast<int>(face)][color ? 1 : 0];
  if (fallbacks == nullptr) {
    fallbacks = std::make_unique<Fallbacks>();
    fallbacks->pattern = facePattern(m_family, face, color);
    FcResult result = FcResultNoMatch;
    if (fallbacks->pattern != nullptr) {
      fallbacks->fonts = FcFontSort(nullptr, fallbacks->pattern.get(), FcTrue, nullptr, &result);
    }
  }
  if (fallbacks->fonts == nullptr) {
    return nullptr;
  }
  for (FcPattern* font : std::span(fallbacks->fonts->fonts, static_cast<std::size_t>(fallbacks->fonts->nfont))) {
    FcCharSet* characters = nullptr;
    if (FcPatternGetCharSet(font, FC_CHARSET, 0, &characters) == FcResultMatch
        && FcCharSetHasChar(characters, codepoint) == FcTrue) {
      const Pattern prepared(FcFontRenderPrepare(nullptr, fallbacks->pattern.get(), font));
      const auto match = fontMatch(prepared.get());
      return match ? openFace(match->file, match->index, match->embolden, face) : nullptr;
    }
  }
  return nullptr;
}

const TerminalGlyphAtlas::Glyph* TerminalGlyphAtlas::glyph(char32_t codepoint, Face face, float scale) {
  const auto units = static_cast<std::uint16_t>(std::clamp(std::lround(scale * kScaleUnit), 1L, 16L * kScaleUnit));
  const Key key{codepoint, face, units};
  scale = static_cast<float>(units) / kScaleUnit;
  const auto scaled = [scale](int px) { return static_cast<int>(std::lround(static_cast<float>(px) * scale)); };
  const int cellWidth = scaled(m_cellWidth);
  const int cellHeight = scaled(m_cellHeight);
  const int baseline = scaled(m_baseline);
  if (auto it = m_glyphs.find(key); it != m_glyphs.end()) {
    return it->second.width == 0 ? nullptr : &it->second;
  }
  if (m_missing.contains(key)) {
    return nullptr;
  }
  if (std::vector<std::uint8_t> alpha;
      terminal_sprites::draw(codepoint, cellWidth, cellHeight, std::max(1, scaled(m_strokeThickness)), alpha)) {
    return sprite(key, alpha, cellWidth, cellHeight, baseline);
  }

  FontFace* font = faceFor(face);
  FT_UInt index = font != nullptr ? FT_Get_Char_Index(font->face, codepoint) : 0;
  // Pictographs from U+1F000 default to emoji presentation: a colour font first. Other symbols prefer a text face.
  const bool emoji = codepoint >= 0x1F000;
  for (const bool color : {emoji, !emoji}) {
    if (index != 0) {
      break;
    }
    font = fallbackFor(face, codepoint, color);
    index = font != nullptr ? FT_Get_Char_Index(font->face, codepoint) : 0;
  }
  return rasterize(key, font, index);
}

const TerminalGlyphAtlas::Glyph* TerminalGlyphAtlas::shapedGlyph(std::uint32_t glyphIndex, Face face, float scale) {
  const auto units = static_cast<std::uint16_t>(std::clamp(std::lround(scale * kScaleUnit), 1L, 16L * kScaleUnit));
  const Key key{kGlyphIndexBit | glyphIndex, face, units};
  if (auto it = m_glyphs.find(key); it != m_glyphs.end()) {
    return it->second.width == 0 ? nullptr : &it->second;
  }
  if (m_missing.contains(key)) {
    return nullptr;
  }
  return rasterize(key, faceFor(face), glyphIndex);
}

void TerminalGlyphAtlas::shape(std::span<const char32_t> run, Face face, std::span<std::uint32_t> out) {
  std::ranges::fill(out, kCodepoint);
  FontFace* font = faceFor(face);
  if (font == nullptr || font->color || run.size() < 2) {
    return;
  }
  if (font->shaper == nullptr) {
    font->shaper = hb_ft_font_create_referenced(font->face);
  }
  hb_buffer_t* buffer = hb_buffer_create();
  hb_buffer_add_utf32(buffer, reinterpret_cast<const std::uint32_t*>(run.data()), static_cast<int>(run.size()), 0,
                      static_cast<int>(run.size()));
  hb_buffer_set_direction(buffer, HB_DIRECTION_LTR);
  hb_buffer_set_script(buffer, HB_SCRIPT_LATIN);
  hb_buffer_set_cluster_level(buffer, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_CHARACTERS);
  hb_shape(font->shaper, buffer, nullptr, 0);
  unsigned count = 0;
  const hb_glyph_info_t* info = hb_buffer_get_glyph_infos(buffer, &count);
  // Fira Code style: one glyph per cell (calt alternates). Classic ligatures: one glyph for several cells.
  for (unsigned i = 0; i < count; ++i) {
    const std::uint32_t cluster = info[i].cluster;
    const std::uint32_t next = i + 1 < count ? info[i + 1].cluster : static_cast<std::uint32_t>(run.size());
    if (cluster >= run.size() || next <= cluster) {
      continue; // a cell with several glyphs (a mark): keep the plain codepoint
    }
    if (info[i].codepoint != FT_Get_Char_Index(font->face, run[cluster]) || next - cluster > 1) {
      out[cluster] = info[i].codepoint;
      for (std::uint32_t covered = cluster + 1; covered < next; ++covered) {
        out[covered] = kCovered;
      }
    }
  }
  hb_buffer_destroy(buffer);
}

const TerminalGlyphAtlas::Glyph* TerminalGlyphAtlas::rasterize(const Key& key, FontFace* font, unsigned index) {
  const float scale = static_cast<float>(key.scale) / kScaleUnit;
  const auto scaled = [scale](int px) { return static_cast<int>(std::lround(static_cast<float>(px) * scale)); };
  const int cellWidth = scaled(m_cellWidth);
  const int cellHeight = scaled(m_cellHeight);
  const int baseline = scaled(m_baseline);
  const std::uint16_t units = key.scale;
  const FT_Int32 loadFlags = font != nullptr && font->color ? FT_LOAD_COLOR : FT_LOAD_TARGET_LIGHT;
  // Faces stay at the grid size; a scaled glyph sizes its face for this one load.
  const bool resize = font != nullptr && units != kScaleUnit && FT_IS_SCALABLE(font->face);
  if (resize) {
    FT_Set_Pixel_Sizes(font->face, 0, static_cast<FT_UInt>(std::lround(m_pixelSize * scale)));
  }
  const bool loaded = index != 0 && FT_Load_Glyph(font->face, index, loadFlags) == 0;
  if (resize) {
    FT_Set_Pixel_Sizes(font->face, 0, static_cast<FT_UInt>(std::lround(m_pixelSize)));
  }
  if (!loaded) {
    m_missing.insert(key);
    return nullptr;
  }
  FT_GlyphSlot slot = font->face->glyph;
  if (font->embolden && !font->color) {
    FT_GlyphSlot_Embolden(slot);
  }
  if (font->oblique && !font->color) {
    FT_GlyphSlot_Oblique(slot);
  }
  if ((slot->format != FT_GLYPH_FORMAT_BITMAP && FT_Render_Glyph(slot, FT_RENDER_MODE_LIGHT) != 0)
      || (slot->bitmap.pixel_mode != FT_PIXEL_MODE_GRAY && slot->bitmap.pixel_mode != FT_PIXEL_MODE_BGRA)) {
    m_missing.insert(key);
    return nullptr;
  }

  Glyph g{};
  const auto& bitmap = slot->bitmap;
  const bool bgra = bitmap.pixel_mode == FT_PIXEL_MODE_BGRA;
  const int srcW = static_cast<int>(bitmap.width);
  const int srcH = static_cast<int>(bitmap.rows);
  // A colour glyph shrinks to fit two cells; box filtering keeps it smooth.
  const float shrink = bgra && srcW > 0 && srcH > 0
                           ? std::min({1.0F, 2.0F * static_cast<float>(cellWidth) / static_cast<float>(srcW),
                                       static_cast<float>(cellHeight) / static_cast<float>(srcH)})
                           : 1.0F;
  const int w = std::max(bgra ? 1 : 0, static_cast<int>(std::lround(static_cast<float>(srcW) * shrink)));
  const int h = std::max(bgra ? 1 : 0, static_cast<int>(std::lround(static_cast<float>(srcH) * shrink)));
  if (srcW > 0 && srcH > 0) {
    int x = 0;
    int y = 0;
    if (!place(w + kPadding, h + kPadding, x, y)) {
      return nullptr;
    }
    for (int row = 0; row < h; ++row) {
      std::uint8_t* dst =
          m_pixels.get() + (static_cast<std::size_t>(y + row) * kWidth + static_cast<std::size_t>(x)) * kBytesPerPixel;
      for (int col = 0; col < w; ++col, dst += kBytesPerPixel) {
        if (!bgra) {
          const std::uint8_t a = bitmap.buffer[static_cast<std::ptrdiff_t>(row) * bitmap.pitch + col];
          dst[0] = dst[1] = dst[2] = dst[3] = a;
          continue;
        }
        // Average the source pixels this destination pixel covers (premultiplied BGRA in, RGBA out).
        const int sx0 = col * srcW / w;
        const int sx1 = std::max(sx0 + 1, (col + 1) * srcW / w);
        const int sy0 = row * srcH / h;
        const int sy1 = std::max(sy0 + 1, (row + 1) * srcH / h);
        std::uint32_t sum[4] = {};
        for (int sy = sy0; sy < sy1; ++sy) {
          const std::uint8_t* src = bitmap.buffer + static_cast<std::ptrdiff_t>(sy) * bitmap.pitch + sx0 * 4;
          for (int sx = sx0; sx < sx1; ++sx, src += 4) {
            sum[0] += src[2];
            sum[1] += src[1];
            sum[2] += src[0];
            sum[3] += src[3];
          }
        }
        const auto n = static_cast<std::uint32_t>((sx1 - sx0) * (sy1 - sy0));
        for (int c = 0; c < 4; ++c) {
          dst[c] = static_cast<std::uint8_t>(sum[c] / n);
        }
      }
    }
    m_dirtyTop = std::min(m_dirtyTop, y);
    m_dirtyBottom = std::max(m_dirtyBottom, y + h);
    g = Glyph{
        .x = static_cast<std::uint16_t>(x),
        .y = static_cast<std::uint16_t>(y),
        .width = static_cast<std::uint16_t>(w),
        .height = static_cast<std::uint16_t>(h),
        .left = static_cast<std::int16_t>(bgra ? (2 * cellWidth - w) / 2 : slot->bitmap_left),
        .top = static_cast<std::int16_t>(bgra ? baseline - (cellHeight - h) / 2 : slot->bitmap_top),
        .color = bgra,
    };
  }
  auto [it, inserted] = m_glyphs.emplace(key, g);
  return it->second.width == 0 ? nullptr : &it->second;
}

// A sprite fills its cell exactly: origin at the cell's top left.
const TerminalGlyphAtlas::Glyph* TerminalGlyphAtlas::sprite(const Key& key, const std::vector<std::uint8_t>& alpha, int width,
                                                           int height, int baseline) {
  int x = 0;
  int y = 0;
  if (!place(width + kPadding, height + kPadding, x, y)) {
    return nullptr;
  }
  for (int row = 0; row < height; ++row) {
    std::uint8_t* dst =
        m_pixels.get() + (static_cast<std::size_t>(y + row) * kWidth + static_cast<std::size_t>(x)) * kBytesPerPixel;
    for (int col = 0; col < width; ++col, dst += kBytesPerPixel) {
      dst[0] = dst[1] = dst[2] = dst[3] = alpha[static_cast<std::size_t>(row) * width + col];
    }
  }
  m_dirtyTop = std::min(m_dirtyTop, y);
  m_dirtyBottom = std::max(m_dirtyBottom, y + height);
  const Glyph g{.x = static_cast<std::uint16_t>(x),
                .y = static_cast<std::uint16_t>(y),
                .width = static_cast<std::uint16_t>(width),
                .height = static_cast<std::uint16_t>(height),
                .left = 0,
                .top = static_cast<std::int16_t>(baseline),
                .color = false};
  return &m_glyphs.insert_or_assign(key, g).first->second;
}

std::unique_ptr<std::uint8_t, TerminalGlyphAtlas::FreeDeleter> TerminalGlyphAtlas::allocatePixels(int height) {
  auto* p = static_cast<std::uint8_t*>(
      std::calloc(static_cast<std::size_t>(kWidth) * static_cast<std::size_t>(height), kBytesPerPixel));
  if (p == nullptr) {
    throw std::bad_alloc();
  }
  return std::unique_ptr<std::uint8_t, FreeDeleter>(p);
}

bool TerminalGlyphAtlas::place(int width, int height, int& x, int& y) {
  if (width > kWidth) {
    return false;
  }
  if (m_shelfX + width > kWidth) {
    m_shelfY += m_shelfHeight;
    m_shelfX = 0;
    m_shelfHeight = 0;
  }
  if (m_shelfY + height > m_height) {
    int grown = m_height;
    while (grown < m_shelfY + height) {
      grown *= 2;
    }
    if (grown > kMaxHeight) {
      m_full = true;
      return false;
    }
    auto pixels = allocatePixels(grown);
    std::memcpy(pixels.get(), m_pixels.get(), static_cast<std::size_t>(kWidth) * static_cast<std::size_t>(m_height) * kBytesPerPixel);
    m_pixels = std::move(pixels);
    m_height = grown;
    m_dirtyTop = 0;
    m_dirtyBottom = m_height;
  }
  x = m_shelfX;
  y = m_shelfY;
  m_shelfX += width;
  m_shelfHeight = std::max(m_shelfHeight, height);
  return true;
}

bool TerminalGlyphAtlas::commitPending() const noexcept {
  return !m_texture.valid() || m_textures == nullptr || m_texture.generation != m_textures->generation()
         || m_texture.height != m_height || m_dirtyTop < m_dirtyBottom;
}

bool TerminalGlyphAtlas::commit(TextureManager& textures) {
  if (m_textures != nullptr && (m_textures != &textures || m_texture.generation != textures.generation())) {
    m_textures->unload(m_texture);
  }
  m_textures = &textures;
  const bool renew = !m_texture.valid() || m_texture.height != m_height;
  bool sent = true;
  if (renew) {
    sent = textures.replace(m_texture, m_pixels.get(), kWidth, m_height, TextureDataFormat::Rgba, TextureFilter::Nearest);
  } else if (m_dirtyTop < m_dirtyBottom) {
    const std::size_t offset = static_cast<std::size_t>(m_dirtyTop) * kWidth * kBytesPerPixel;
    sent = textures.updateSubImage(m_texture, m_pixels.get() + offset, 0, m_dirtyTop, kWidth,
                                   m_dirtyBottom - m_dirtyTop, TextureDataFormat::Rgba);
  }
  if (!sent) {
    // The rows stay dirty: the next commit sends them again.
    m_uploadFailed = true;
    return false;
  }
  if(renew&&std::getenv("ANDROMEDA_RENDER_INVENTORY")!=nullptr) std::fprintf(stderr,"TEXMEM role gen=%llu id=%u role=terminal_atlas w=%d h=%d bpp=%d cpu_bytes=%llu\n",static_cast<unsigned long long>(m_texture.generation),static_cast<unsigned>(m_texture.id.value()),kWidth,m_height,static_cast<int>(kBytesPerPixel),static_cast<unsigned long long>(kWidth)*m_height*kBytesPerPixel);
  m_dirtyTop = m_height;
  m_dirtyBottom = 0;
  m_uploadFailed = false;
  return renew;
}
