#pragma once

#include "core/sys/secure_wipe.h"
#include "render/core/renderer.h"
#include "render/core/texture_handle.h"
#include "render/text/family_fonts.h"
#include "render/text/text_glyph_atlas.h"
#include "util/bounded_cache.h"

#include <atomic>
#include <cstddef>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <list>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

// Forward declarations to avoid dragging Pango headers into every TU.
using PangoContext = struct _PangoContext;
using PangoFontDescription = struct _PangoFontDescription;
using PangoFontMap = struct _PangoFontMap;
using PangoLayout = struct _PangoLayout;

class RenderBackend;
class TextureManager;
struct Color;
struct Mat3;

// CairoTextRenderer's shaped text: one layout, or (TextFont::hangWraps) blocks of whole paragraphs, one per run that
// shares a hanging indent, stacked top to bottom. Owns its layouts.
struct ShapedText {
  struct Block {
    PangoLayout* layout = nullptr;
    int start = 0; // byte offset of the block's first paragraph in the text
    int y = 0;     // Pango units from the top of the text
  };
  std::vector<Block> blocks;

  ShapedText() = default;
  explicit ShapedText(PangoLayout* layout);
  ShapedText(ShapedText&& other) noexcept;
  ShapedText& operator=(ShapedText&& other) noexcept;
  ShapedText(const ShapedText&) = delete;
  ShapedText& operator=(const ShapedText&) = delete;
  ~ShapedText();
};

// Pango/Cairo-backed text renderer.
//
// Rasterizes a shaped PangoLayout into an ARGB32 Cairo surface, uploads it as
// a premultiplied RGBA texture, and submits glyph quads to RenderBackend.
// Handles Latin, CJK, Arabic, BiDi, and COLR v1 emoji via fontconfig fallback.
//
// measure() and truncate() do not require a current render context.
// draw() needs the render backend context current (creates/binds textures).
class CairoTextRenderer {
public:
  struct TextMetrics {
    float width = 0.0F;
    float left = 0.0F;
    float right = 0.0F;
    float top = 0.0F;       // negative — above baseline
    float bottom = 0.0F;    // positive — below baseline
    float inkTop = 0.0F;    // negative — visible ink above baseline
    float inkBottom = 0.0F; // positive — visible ink below baseline
    float inkLeft = 0.0F;   // visible ink left edge relative to layout origin
    float inkRight = 0.0F;  // visible ink right edge relative to layout origin
    float capHeight = 0.0F; // measured baseline-to-cap-top of 'H' (0 if unavailable)
    int lineCount = 0;      // laid-out line count (0 for empty text)
    // Left edge of the leftmost line within maxWidth; rasterizeLayout crops it.
    float alignOffsetX = 0.0F;
    bool ellipsized = false;
  };

  CairoTextRenderer();
  ~CairoTextRenderer();

  CairoTextRenderer(const CairoTextRenderer&) = delete;
  CairoTextRenderer& operator=(const CairoTextRenderer&) = delete;

  void initialize(RenderBackend* backend, TextureManager* textures);
  // Measuring needs only initialize(); drawing needs the backend too.
  void attachBackend(RenderBackend* backend, TextureManager* textures) noexcept {
    m_backend = backend;
    m_textureManager = textures;
  }
  void cleanup();

  // App zygote, before fork on its only thread: loads the fonts listed in `file` (one Pango font description per
  // line) into a font map that the next initialize() in this process adopts.
  static void preloadFonts(const std::vector<std::filesystem::path>& files);
  // Records the first fonts this process loads; cleanup() writes them to `file` for preloadFonts().
  static void recordFontsTo(std::filesystem::path file);

  void setFontFamily(std::string family);
  // Multiplies every text size (accessibility text_scale); symbols drawn by the glyph renderer keep their size.
  void setTextScale(float scale);
  void setBaseDirection(bool rtl);
  void notifyFontConfigChanged();

  // Drops the uploaded glyph textures (keeping CPU-side metrics) so they are
  // re-rasterized on the next draw. Used to recover from GPU memory loss across
  // suspend/resume on drivers that do not preserve VRAM. Requires the render
  // context to be current.
  void invalidateGlyphTextures();
  // Frees entries last drawn before `cutoff`; keeps the most recent one. Requires the render context to be current.
  void evictUnusedBefore(std::chrono::steady_clock::time_point cutoff);
  // Frees the shaped and paragraph layouts and the text metrics; rasters and glyph atlases stay.
  void releaseLayouts();
  void abandonGlyphTextures() noexcept;
  // Off while sensitive text (a revealed password) is measured or drawn: no cache keeps it. Its rasters live until
  // releaseTransient(), which the owner calls once the GPU is done with the last frame.
  void setCaching(bool enabled) noexcept { m_caching = enabled; }
  void releaseTransient();
  // Every renderer drops its caches at its next releaseTransient(): text drawn unmasked (a password field masked
  // again) must not stay cached.
  static void forgetAllText() noexcept { s_textEpoch.fetch_add(1, std::memory_order_relaxed); }
  // True when a cache keeps `text` (raster or metrics).
  [[nodiscard]] bool holdsText(std::string_view text) const;

  [[nodiscard]] TextMetrics measure(
      float contentScale, std::string_view text, float fontSize, const TextFont& font = {}, float maxWidth = 0.0F,
      int maxLines = 0, TextAlign align = TextAlign::Start, TextEllipsize ellipsize = TextEllipsize::End,
      bool useMarkup = false
  );
  // Metrics of `font` (an empty family = the active family set by setFontFamily()).
  // `capitals`: with their height; else its top and bottom only, which every font has itself.
  [[nodiscard]] TextMetrics
  measureFont(float contentScale, float fontSize, const TextFont& font = {}, bool capitals = true) const;
  void measureCursorStops(
      float contentScale, std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets,
      std::vector<float>& outStops, const TextFont& font = {}
  );
  void measureCursorStopsWrapped(
      float contentScale, std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets,
      float maxWidth, std::vector<TextCursorStop>& outStops, const TextFont& font = {}
  );
  // See Renderer::prepareText.
  void prepare(float contentScale, std::string_view text, float fontSize, float maxWidth, const TextFont& font);
  void measureCharSpans(
      float contentScale, std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets,
      std::vector<TextCharSpan>& outSpans, const TextFont& font = {}
  );

  // One line of `text` as 8-bit coverage, shaped as draw() shapes it (see TextAlphaRaster).
  [[nodiscard]] TextAlphaRaster
  rasterizeAlpha(float contentScale, std::string_view text, float fontSize, const TextFont& font);
  // The same from the glyphs' outlines: shaped here, filled by the returned job on any thread.
  [[nodiscard]] std::function<TextAlphaRaster()>
  deferAlpha(float contentScale, std::string_view text, float fontSize, const TextFont& font);
  // The whitespace marks draw() overlays on one line of `text` (font.showWhitespace) as coverage over the line's
  // logical box, same frame as rasterizeAlpha; empty when none is shown.
  [[nodiscard]] TextAlphaRaster
  rasterizeWhitespaceMarks(float contentScale, std::string_view text, float fontSize, const TextFont& font);

  // `blur` > 0 draws the text's coverage blurred by that radius (logical px), as a soft shadow.
  void draw(
      float contentScale, float surfaceWidth, float surfaceHeight, float x, float baselineY, std::string_view text,
      float fontSize, const Color& color, const Mat3& transform, const TextFont& font = {}, float maxWidth = 0.0F,
      int maxLines = 0, TextAlign align = TextAlign::Start, TextEllipsize ellipsize = TextEllipsize::End,
      bool useMarkup = false, float blur = 0.0F
  );

private:
  struct CacheKey {
    std::string text;
    TextFont font;
    std::uint32_t sizeBits = 0;     // exact normalized fontSize bits
    std::uint32_t colorRgba = 0;    // packed r<<24|g<<16|b<<8|a
    std::uint32_t maxWidthBits = 0; // exact normalized maxWidth bits; 0 = no limit
    std::uint32_t scaleBits = 0;    // exact normalized contentScale bits
    std::uint32_t blurBits = 0;     // blur radius in raster px; 0 = sharp
    std::uint16_t maxLines = 0;     // 0 = no explicit limit (use '\n'-count fallback)
    TextAlign align = TextAlign::Start;
    TextEllipsize ellipsize = TextEllipsize::End;
    bool useMarkup = false;
    bool joined = false; // the raster of a text whose glyphs overlap, for see-through colours

    bool operator==(const CacheKey& other) const noexcept;
  };
  struct CacheKeyHash {
    std::size_t operator()(const CacheKey& k) const noexcept;
  };

  // Color-independent key used to cache logical TextMetrics. measure() is
  // called from layout paths that run every frame on dirty surfaces; rebuilding
  // a PangoLayout for each call was the top allocation hot-spot in heaptrack.
  struct MetricsKey {
    std::string text;
    TextFont font;
    std::uint32_t sizeBits = 0;
    std::uint32_t maxWidthBits = 0;
    std::uint32_t scaleBits = 0;
    std::uint16_t maxLines = 0;
    TextAlign align = TextAlign::Start;
    TextEllipsize ellipsize = TextEllipsize::End;
    bool useMarkup = false;

    bool operator==(const MetricsKey& other) const noexcept;
  };
  struct MetricsKeyHash {
    std::size_t operator()(const MetricsKey& k) const noexcept;
  };

  // Color- and text-independent key for measureFont(), which derives font
  // metrics from a font at a given size/scale. measureFont()
  // runs every frame from bar layout; each underlying pango_context_get_metrics
  // call makes Pango accumulate internal cache structures that are never
  // reclaimed during the run (heaptrack: top leak, ~24MB over a 30m session).
  // Memoizing collapses ~15k calls/run down to the handful of distinct fonts.
  // An empty family means the active family; clearCaches() runs when it changes.
  struct FontMetricsKey {
    TextFont font;
    std::uint32_t sizeBits = 0;
    std::uint32_t scaleBits = 0;
    bool capitals = true;
    bool operator==(const FontMetricsKey& other) const noexcept;
  };
  struct FontMetricsKeyHash {
    std::size_t operator()(const FontMetricsKey& k) const noexcept;
  };

  // A very tall text block can exceed the backend texture limit (typically
  // 4096 or 8192). We slice the Pango layout into N vertically-stacked tiles,
  // each its own texture sized within that limit. draw() emits one quad per tile;
  // tiles abut on exact buffer-pixel boundaries so there is no visible seam.
  struct Tile {
    TextureHandle texture;
    int pixelHeight = 0;  // raster pixels
    int pixelYOffset = 0; // from top of full layout, in raster pixels
  };

  struct QuadRun {
    bool color = false;      // from the colour atlas
    std::uint32_t ink = 0;   // 0xRRGGBBAA; 0 = the draw colour
    std::vector<float> positions;
    std::vector<float> texcoords;
  };

  // The height of a type above and below its baseline, in Pango units.
  struct TypeExtent {
    int ascent = 0;
    int descent = 0;
  };

  struct CacheEntry {
    std::vector<Tile> tiles;
    // Whitespace marks (TextFont::showWhitespace) as alpha coverage in the surface's frame: bands of the surface, each
    // markWidth wide. Empty when no mark is shown. Drawn with the mark ink, over the glyphs.
    std::vector<Tile> markTiles;
    int markWidth = 0;
    int pixelWidth = 0;   // total raster surface pixel width
    int pixelHeight = 0;  // total raster surface pixel height (sum of tiles)
    float baselinePx = 0; // baseline from top of full layout, in raster pixels
    float inkOffsetX = 0; // raster px from surface left to logical text origin
    TextMetrics metrics;  // logical metrics in logical (unscaled) pixels
    std::size_t bytes = 0;
    // Rgba: premul RGBA tiles. Coverage: alpha tiles, tint in shader. Atlas / ColorAtlas: no tiles, quads into
    // m_atlas / m_colorAtlas.
    // Runs: a spanned text's quads in both atlases.
    enum class Ink : std::uint8_t { Rgba, Coverage, Atlas, ColorAtlas, Runs } ink = Ink::Rgba;
    std::vector<float> quadPositions; // Atlas: x, y per vertex, raster px from the surface top-left
    std::vector<float> quadTexcoords;
    std::vector<QuadRun> runs;
    bool overlaps = false; // Atlas, Runs: glyphs lie on one another, as joined Devanagari and Arabic letters do
    std::uint64_t atlasGeneration = 0; // atlasOf(entry).generation() the quads were built against
    std::uint64_t colorGeneration = 0; // Runs: the colour atlas's
  };

  using Shaped = ShapedText;
  struct MeasuredText {
    TextMetrics metrics;
    std::size_t keyBytes = 0;
  };
  struct ShapedFrame {
    Shaped shaped;
    std::uint64_t frame = 0;
  };
  // Pango does not report a layout's memory: the listed bytes are this estimate.
  static std::size_t layoutBytes(const Shaped& shaped) noexcept;

  // Font description for `font` at a raster pixel size; an empty family resolves to
  // the active family. Caller owns it (pango_font_description_free).
  PangoFontDescription* newFontDescription(const TextFont& font, float rasterSize, float opsz) const;
  // The advance of a space of `font` in Pango units, measured once per font and size.
  int spaceAdvance(float contentScale, float fontSize, const TextFont& font) const;
  // A run of paragraphs of a spanned text with its spans moved to its own bytes, shaped once: an edit in a long text
  // shapes only the run it changed.
  struct ParagraphKey {
    std::string text;
    TextSpans spans;
    TextFont font; // without spans
    std::uint32_t sizeBits = 0;
    std::uint32_t maxWidthBits = 0;
    std::uint32_t scaleBits = 0;
    int hang = 0;

    bool operator==(const ParagraphKey&) const = default;
  };
  struct ParagraphKeyHash {
    std::size_t operator()(const ParagraphKey& k) const noexcept;
  };

  // shape() for a wrapping spanned text, a layout per paragraph.
  Shaped shapeParagraphs(float contentScale, std::string_view text, float fontSize, const TextFont& font, float maxWidthPxScaled) const;
  // The cached layout of `key`, shaped on a miss. The caller owns a reference.
  PangoLayout* paragraphLayout(ParagraphKey key, float contentScale, float fontSize, float maxWidthPxScaled) const;
  // The context that finds `font` soonest for `text`.
  PangoContext* contextFor(const TextFont& font, float rasterSize, float fontSize, std::string_view text) const;
  // Build a PangoLayout at the given scaled size. Caller owns the layout (g_object_unref).
  PangoLayout* buildLayout(
      float contentScale, std::string_view text, float fontSize, const TextFont& font, float maxWidthPxScaled,
      int maxLines, TextAlign align, TextEllipsize ellipsize = TextEllipsize::End, bool useMarkup = false
  ) const;
  // Gives `layout`, its text already set, the types, inks and concealed ranges of font.spans.
  void applySpans(PangoLayout* layout, float contentScale, float fontSize, const TextFont& font) const;
  [[nodiscard]] TypeExtent typeExtent(const TextFont& font, FontWeight weight, float rasterSize, float opsz) const;
  // buildLayout for measure, draw and wrapped carets; with font.hangWraps, a wrapping paragraph's continuation rows
  // hang under its leading whitespace.
  Shaped shape(
      float contentScale, std::string_view text, float fontSize, const TextFont& font, float maxWidthPxScaled,
      int maxLines, TextAlign align, TextEllipsize ellipsize = TextEllipsize::End, bool useMarkup = false
  ) const;
  // Render a layout into a new GL texture; fills out fields of `entry`.
  // When `tinted` is true, rasterizes as CAIRO_FORMAT_A8 and uploads alpha
  // coverage so the color is applied via u_tint at draw time. When false,
  // rasterizes as CAIRO_FORMAT_ARGB32 with `color` baked in (for COLR emoji
  // content). `blurPx` > 0 pads the surface by the blur reach and blurs the coverage (tinted only).
  void rasterizeLayout(
      float contentScale, const Shaped& shaped, const Color& color, bool tinted, float strokePx, const TextFont& font,
      CacheEntry& entry, bool atlas = false, int blurPx = 0, bool perGlyph = false
  );
  // Rasterizes the marks of `shaped` (font.showWhitespace) into entry.markTiles. `originX`/`originY` place the
  // layout's top-left in the entry's pxWidth x pxHeight surface.
  void rasterizeMarks(
      const Shaped& shaped, const TextFont& font, int pxWidth, int pxHeight, int originX, int originY, CacheEntry& entry
  );
  // The backend's texture size limit, queried once.
  int textureLimit();
  // Fills entry with quads into `atlas`, or with `perGlyph` into both atlases by glyph kind and span ink; false when
  // a glyph cannot come from an atlas (no Cairo font, unknown glyph).
  bool buildAtlasQuads(
      TextGlyphAtlas& atlas, const Shaped& shaped, int originXPx, int extraTopPx, CacheEntry& entry, bool perGlyph
  );
  [[nodiscard]] const TextGlyphAtlas& atlasOf(const CacheEntry& entry) const noexcept {
    return entry.ink == CacheEntry::Ink::ColorAtlas ? m_colorAtlas : m_atlas;
  }
  // Extract logical metrics from a laid-out PangoLayout, dividing by PANGO_SCALE and by scale.
  TextMetrics metricsFromLayout(float contentScale, const Shaped& shaped) const;

  CacheEntry* lookupOrRasterize(
      float contentScale, std::string_view text, float fontSize, const TextFont& font, float maxWidth, int maxLines,
      TextAlign align, const Color& color, TextEllipsize ellipsize = TextEllipsize::End, bool useMarkup = false,
      float blur = 0.0F
  );
  void releaseEntry(CacheKey& key, CacheEntry& entry, bool unload) noexcept;
  // The text measure() shaped for `key`, now owned by the caller; empty when none is kept.
  Shaped takeShaped(const MetricsKey& key);
  void rememberMetrics(MetricsKey key, const TextMetrics& metrics);
  void clearCaches();
  // Re-read fontconfig when a font has been registered (by any surface) since the
  // last measure/draw, so newly loaded plugin fonts become resolvable here.
  void maybeSyncFontConfig();

  bool m_fontConfigInitialized = false;
  mutable std::vector<std::string> m_recordedFonts;
  std::uint64_t m_syncedFontGeneration = 0;
  std::string m_fontFamily = "sans-serif";
  bool m_baseDirRtl = false;

  PangoFontMap* m_fontMap = nullptr;      // owned
  PangoContext* m_pangoContext = nullptr; // owned
  mutable FamilyFonts m_familyFonts;
  RenderBackend* m_backend = nullptr;
  TextureManager* m_textureManager = nullptr;

  // Evicting unloads the tiles and wipes the key text.
  BoundedCache<CacheKey, CacheEntry, CacheKeyHash> m_cache;
  int m_glMaxTextureSize = 0; // lazy-queried on first rasterize

  static constexpr std::size_t kMaxMetricsEntries = 1024;
  static constexpr std::size_t kMaxShapedLayouts = 256; // per frame
  static constexpr std::size_t kMaxParagraphs = 1024;
  static constexpr std::size_t kMaxFontMetricsEntries = 64;

  // The memos below that are read per label and frame are only peeked: a hit is a hash and a compare, and the entry
  // shaped longest ago leaves first. Evicting a measured text wipes its key.
  BoundedCache<MetricsKey, MeasuredText, MetricsKeyHash> m_metricsCache{
      "text.metrics", {.entries = kMaxMetricsEntries},
      [](const MeasuredText& m) { return sizeof(MetricsKey) + sizeof(MeasuredText) + m.keyBytes; },
      [](MetricsKey& key, MeasuredText&) { util::secureWipe(key.text); }
  };
  // Font numbers every measure needs: kept while hidden and locked.
  mutable BoundedCache<FontMetricsKey, TextMetrics, FontMetricsKeyHash> m_fontMetricsCache{
      "text.font-metrics", {.entries = kMaxFontMetricsEntries},
      [](const TextMetrics&) { return sizeof(FontMetricsKey) + sizeof(TextMetrics); }
  };
  mutable BoundedCache<FontMetricsKey, int, FontMetricsKeyHash> m_spaceAdvanceCache{
      "text.space-advance", {.entries = kMaxFontMetricsEntries},
      [](const int&) { return sizeof(FontMetricsKey) + sizeof(int); }
  };
  // Keyed by family, weight and raster size.
  mutable BoundedCache<FontMetricsKey, TypeExtent, FontMetricsKeyHash> m_typeExtents{
      "text.type-extents", {.entries = kMaxFontMetricsEntries},
      [](const TypeExtent&) { return sizeof(FontMetricsKey) + sizeof(TypeExtent); }
  };
  float m_textScale = 1.0F;
  bool m_caching = true;
  std::list<CacheEntry> m_transient;
  // Glyph pages grow on demand and are released on idle expiry.
  TextGlyphAtlas m_atlas{"glyphs.text", TextureDataFormat::Alpha, 512, 2048};
  TextGlyphAtlas m_colorAtlas{"glyphs.emoji", TextureDataFormat::Rgba, 256, 1024};
  std::chrono::steady_clock::time_point m_atlasLastUsed{};
  std::chrono::steady_clock::time_point m_colorAtlasLastUsed{};
  std::vector<float> m_runPositions; // draw() scratch: atlas quads in surface pixels
  // Layouts measure() shaped, so a draw miss of the same key takes one instead of shaping again. releaseTransient()
  // (frame start) drops those of the frame before the last: a layout lives about one frame.
  BoundedCache<MetricsKey, ShapedFrame, MetricsKeyHash> m_shaped{
      "text.shaped", {.entries = 2 * kMaxShapedLayouts},
      [](const ShapedFrame& s) { return layoutBytes(s.shaped); }
  };
  std::uint64_t m_frame = 0;
  std::size_t m_shapedLayouts = 0; // layouts m_shaped holds of m_frame: kMaxShapedLayouts, or one larger text alone
  // Shaped paragraphs of long spanned texts; read only when a text is shaped, so least recently used leaves first.
  mutable BoundedCache<ParagraphKey, ShapedText, ParagraphKeyHash> m_paragraphs{
      "text.paragraphs", {.entries = kMaxParagraphs}, [](const ShapedText& s) { return layoutBytes(s); }
  };
  std::uint64_t m_textEpoch = 0; // the s_textEpoch this renderer's caches were last cleared for
  inline static std::atomic<std::uint64_t> s_textEpoch{0};
};
