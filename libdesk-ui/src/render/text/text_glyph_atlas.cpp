#include "render/text/text_glyph_atlas.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
  bool inventory() { static const bool enabled=std::getenv("ANDROMEDA_RENDER_INVENTORY")!=nullptr; return enabled; }
  int initialSize(int maximum) {
    const char* raw=std::getenv("ANDROMEDA_TEST_ATLAS_INITIAL");
    if(!raw)return maximum;
    const int size=std::atoi(raw);
    return size==256||size==512||size==1024?std::min(size,maximum):maximum;
  }
  thread_local std::uint64_t proofGrowths=0;
  thread_local std::uint64_t proofFallbacks=0;
  bool preserveGrowth() { static const bool enabled=std::getenv("ANDROMEDA_TEST_ATLAS_PRESERVE")!=nullptr; return enabled; }

  constexpr int kPad = 1; // empty texels around each glyph, so linear filtering never reads a neighbour
} // namespace

std::size_t TextGlyphAtlas::KeyHash::operator()(const Key& k) const noexcept {
  std::size_t h = std::hash<const void*>{}(k.font);
  h ^= (static_cast<std::size_t>(k.glyph) << 2U | static_cast<std::size_t>(k.phase)) + 0x9e3779b97f4a7c15ULL + (h << 6U)
       + (h >> 2U);
  return h;
}

std::uint64_t textAtlasProofGrowths() noexcept { return proofGrowths; }
std::uint64_t textAtlasProofFallbacks() noexcept { return proofFallbacks; }

TextGlyphAtlas::TextGlyphAtlas(TextureDataFormat format,int size):m_format(format),m_size(initialSize(size)),m_maxSize(size) {}

TextGlyphAtlas::~TextGlyphAtlas() { forgetGlyphs(); }

void TextGlyphAtlas::forgetGlyphs() {
  for (auto& [key, slot] : m_glyphs) {
    cairo_scaled_font_destroy(key.font);
  }
  m_glyphs.clear();
  m_shelves.clear();
  m_extraPages.clear();
  m_nextShelfY = 0;
  ++m_generation;
  ++m_contentGeneration;
  std::vector<std::uint8_t>().swap(m_growthPixels);
}

void TextGlyphAtlas::clear(TextureManager* textures) {
  if (textures != nullptr && m_texture.id != 0) {
    textures->unload(m_texture);
  }
  if (textures != nullptr) for (auto& p : m_extraPages) textures->unload(p.texture);
  m_texture = {};
  forgetGlyphs();
}

void TextGlyphAtlas::abandon() noexcept {
  m_texture = {};
  forgetGlyphs();
}

bool TextGlyphAtlas::placeIn(std::vector<Shelf>& shelves, int& nextY, int pageWidth, int pageHeight, int width, int height, int& x, int& y) {
  if (width > pageWidth || height > pageHeight) {
    return false;
  }
  // The lowest shelf that fits, wasting at most a quarter of its height.
  Shelf* best = nullptr;
  for (Shelf& shelf : shelves) {
    if (shelf.height >= height && shelf.height <= height + height / 4 + 2 && shelf.x + width <= pageWidth
        && (best == nullptr || shelf.height < best->height)) {
      best = &shelf;
    }
  }
  if (best == nullptr) {
    if (nextY + height > pageHeight) {
      return false;
    }
    best = &shelves.emplace_back(Shelf{.y = nextY, .height = height, .x = 0});
    nextY += height;
  }
  x = best->x;
  y = best->y;
  best->x += width;
  return true;
}

bool TextGlyphAtlas::place(int width, int height, int& x, int& y) {
  if (!placeIn(m_shelves, m_nextShelfY, m_size, m_size, width, height, x, y)) return false;
  if(inventory()) std::fprintf(stderr,"TEXMEM atlas_place gen=%llu id=%u page=%llu x=%d y=%d w=%d h=%d\n",static_cast<unsigned long long>(m_texture.generation),static_cast<unsigned>(m_texture.id.value()),static_cast<unsigned long long>(m_generation),x,y,width,height);
  return true;
}

bool TextGlyphAtlas::paged() const noexcept {
  static const bool enabled = std::getenv("ANDROMEDA_TEST_ATLAS_PAGES") != nullptr;
  return enabled && m_size < m_maxSize;
}

bool TextGlyphAtlas::placePaged(TextureManager& textures,int width,int height,int& x,int& y,std::uint16_t& page) {
  // Proof-only: a small first coverage page and larger stable later pages; the old pixel budget still holds.
  static const char* const tieredMode = std::getenv("ANDROMEDA_TEST_ATLAS_TIERED");
  const bool tiered = tieredMode != nullptr && m_format == TextureDataFormat::Alpha;
  const bool rectangular = tiered && std::string_view(tieredMode) == "rect";
  if ((!tiered && (width > m_size || height > m_size)) || width > m_maxSize || height > m_maxSize) return false;
  if (place(width,height,x,y)) return true;
  for (std::size_t i=0;i<m_extraPages.size();++i) {
    auto& p=m_extraPages[i];
    if (placeIn(p.shelves,p.nextShelfY,p.texture.width,p.texture.height,width,height,x,y)) {
      page=static_cast<std::uint16_t>(i+1);
      return true;
    }
  }
  // The old physical pixel budget is a hard cap; a failed admission falls back to the layout raster.
  std::size_t cap=static_cast<std::size_t>(m_maxSize/m_size)*(m_maxSize/m_size);
  if (const char* limit=std::getenv("ANDROMEDA_TEST_ATLAS_CAP")) {
    const int requested=std::atoi(limit);
    if(requested>0) cap=std::min(cap,static_cast<std::size_t>(requested));
  }
  std::size_t used=static_cast<std::size_t>(m_size)*m_size;
  for (const auto& p:m_extraPages) used+=static_cast<std::size_t>(p.texture.width)*p.texture.height;
  const std::size_t budget=static_cast<std::size_t>(m_maxSize)*m_maxSize;
  if (m_extraPages.size()+1>=cap || used>=budget) {
    ++proofFallbacks;
    return false;
  }
  int nextWidth=m_size, nextHeight=m_size;
  if(rectangular) {
    // Power-of-two dimensions retain exact binary UV normalisation.
    auto floorPow2=[](std::size_t limit) {
      int n=1;
      while(static_cast<std::size_t>(n)*2<=limit) n*=2;
      return n;
    };
    const auto remain=budget-used;
    nextWidth=floorPow2(std::min<std::size_t>(m_maxSize,remain));
    nextHeight=floorPow2(std::min<std::size_t>(m_maxSize/2,remain/nextWidth));
    if(nextHeight<height) {
      nextHeight=floorPow2(std::min<std::size_t>(m_maxSize,remain));
      nextWidth=floorPow2(std::min<std::size_t>(m_maxSize/2,remain/nextHeight));
    }
  } else if(tiered) {
    const int remaining=static_cast<int>(std::sqrt(static_cast<double>(budget-used)));
    nextWidth=nextHeight=std::min({remaining,m_maxSize,std::max({1280,width,height})});
  }
  if (nextWidth<width || nextHeight<height || nextWidth<=0 || nextHeight<=0 ||
      static_cast<std::size_t>(nextWidth)*nextHeight>budget-used) {
    ++proofFallbacks;
    return false;
  }
  const std::vector<std::uint8_t> zeros(static_cast<std::size_t>(nextWidth)*nextHeight*bytesPerTexel(),0);
  TextureHandle next=textures.loadFromPixels(zeros.data(),nextWidth,nextHeight,m_format,TextureFilter::Linear);
  if (next.id==0) return false;
  m_extraPages.push_back({.texture=next});
  auto& p=m_extraPages.back();
  page=static_cast<std::uint16_t>(m_extraPages.size());
  ++proofGrowths;
  std::fprintf(stderr,"ATLASPROOF page added size=%d height=%d index=%u format=%d\n",nextWidth,nextHeight,static_cast<unsigned>(page),static_cast<int>(m_format));
  return placeIn(p.shelves,p.nextShelfY,nextWidth,nextHeight,width,height,x,y);
}

bool TextGlyphAtlas::growPreserving(TextureManager& textures) {
  if(!preserveGrowth()||m_growthPixels.size()!=static_cast<std::size_t>(m_size)*m_size*bytesPerTexel())return false;
  const int oldSize=m_size;
  const std::vector<std::uint8_t> zeros(static_cast<std::size_t>(m_maxSize)*m_maxSize*bytesPerTexel(),0);
  TextureHandle next=textures.loadFromPixels(zeros.data(),m_maxSize,m_maxSize,m_format,TextureFilter::Linear);
  if(next.id==0)return false;
  if(!textures.updateSubImage(next,m_growthPixels.data(),0,0,oldSize,oldSize,m_format)){
    textures.unload(next);return false;
  }
  // Keep glyph pixel coordinates and shelf state; only the texture mapping changes.
  textures.unload(m_texture);
  m_texture=next;m_size=m_maxSize;++m_generation;
  std::vector<std::uint8_t>().swap(m_growthPixels);
  std::fprintf(stderr,"ATLASPROOF preserve old=%d new=%d format=%d glyphs=%zu\n",oldSize,m_size,static_cast<int>(m_format),m_glyphs.size());
  if(inventory())std::fprintf(stderr,"TEXMEM role gen=%llu id=%u role=text_atlas page=%llu size=%d bpp=%d\n",static_cast<unsigned long long>(m_texture.generation),static_cast<unsigned>(m_texture.id.value()),static_cast<unsigned long long>(m_generation),m_size,bytesPerTexel());
  return true;
}

const TextGlyphAtlas::Glyph*
TextGlyphAtlas::glyph(TextureManager& textures, cairo_scaled_font_t* font, std::uint32_t glyphIndex, int phase, bool* failed) {
  if (failed) *failed=false;
  const Key key{.font = font, .glyph = glyphIndex, .phase = phase};
  if (auto it = m_glyphs.find(key); it != m_glyphs.end()) {
    return it->second.ink ? &it->second.glyph : nullptr;
  }
  if (m_texture.id == 0 || m_texture.generation != textures.generation()) {
    if (m_texture.id != 0) {
      forgetGlyphs();
    }
    // Zeroed, not createEmpty(): filtering at a glyph edge reads the texels between glyphs.
    std::vector<std::uint8_t> zeros(static_cast<std::size_t>(m_size) * m_size * bytesPerTexel(), 0);
    m_texture = textures.loadFromPixels(zeros.data(), m_size, m_size, m_format, TextureFilter::Linear);
    if (m_texture.id == 0) {
      if (failed) *failed=true;
      return nullptr;
    }
    if(preserveGrowth()&&!paged()&&m_size<m_maxSize)m_growthPixels=std::move(zeros);
    if(inventory()) std::fprintf(stderr,"TEXMEM role gen=%llu id=%u role=text_atlas page=%llu size=%d bpp=%d\n",static_cast<unsigned long long>(m_texture.generation),static_cast<unsigned>(m_texture.id.value()),static_cast<unsigned long long>(m_generation),m_size,static_cast<int>(bytesPerTexel()));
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
    std::uint16_t page=0;
    if (!(paged() ? placePaged(textures,width+kPad,height+kPad,x,y,page) : place(width + kPad, height + kPad, x, y))) {
      if (paged() || width+kPad>m_maxSize || height+kPad>m_maxSize) {
        if (failed) *failed=true;
        return nullptr;
      }
      // Proof arm grows directly to the original page maximum; existing generation invalidation rebuilds quads.
      if(m_size<m_maxSize){
        std::fprintf(stderr,"ATLASPROOF grow old=%d new=%d format=%d\n",m_size,m_maxSize,static_cast<int>(m_format));
        ++proofGrowths;
        if(growPreserving(textures))return glyph(textures,font,glyphIndex,phase,failed);
        m_size=m_maxSize;
      }
      // Full: start over. Entries that hold quads of the old page see the new generation and rebuild.
      clear(&textures);
      return glyph(textures, font, glyphIndex, phase, failed);
    }
    const bool rgba = m_format == TextureDataFormat::Rgba;
    cairo_surface_t* surface = cairo_image_surface_create(rgba ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_A8, width, height);
    cairo_t* cr = cairo_create(surface);
    cairo_set_scaled_font(cr, font);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 1.0);
    g.x = shift - left;
    g.y = -top;
    cairo_show_glyphs(cr, &g, 1);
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
    TextureHandle& target=page==0?m_texture:m_extraPages[page-1].texture;
    const bool uploaded=textures.updateSubImage(target, m_scratch.data(), x, y, width, height, m_format);
    if (paged()&&!uploaded) {
      if (failed) *failed=true;
      return nullptr;
    }
    if(!m_growthPixels.empty()){
      if(!uploaded)std::vector<std::uint8_t>().swap(m_growthPixels);
      else for(int row=0;row<height;++row){
        auto* out=m_growthPixels.data()+(static_cast<std::size_t>(y+row)*m_size+x)*bytesPerTexel();
        std::copy_n(m_scratch.data()+static_cast<std::size_t>(row)*rowBytes,rowBytes,out);
      }
    }
    slot.ink = true;
    slot.glyph = Glyph{
        .x = static_cast<std::uint16_t>(x),
        .y = static_cast<std::uint16_t>(y),
        .width = static_cast<std::uint16_t>(width),
        .height = static_cast<std::uint16_t>(height),
        .left = static_cast<std::int16_t>(left),
        .top = static_cast<std::int16_t>(top),
      .page = page,
    };
  }
  auto [it, inserted] = m_glyphs.emplace(Key{.font = cairo_scaled_font_reference(font), .glyph = glyphIndex, .phase = phase}, slot);
  return it->second.ink ? &it->second.glyph : nullptr;
}
