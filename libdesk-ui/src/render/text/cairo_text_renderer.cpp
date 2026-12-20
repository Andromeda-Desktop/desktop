#include "render/text/cairo_text_renderer.h"

#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "render/backend/render_backend.h"
#include "render/core/box_blur.h"
#include "render/core/texture_manager.h"
#include "render/text/font_registry.h"
#include "render/text/font_weight_catalog.h"
#include "render/text/pango_caret.h"
#include "util/secure_wipe.h"

#include <algorithm>
#include <bit>
#include <cairo.h>
#include <climits>
#include <cmath>
#include <cstring>
#include <fontconfig/fontconfig.h>
#include <format>
#include <fstream>
#include <functional>
#include <hb-ot.h>
#include <limits>
#include <numbers>
#include <numeric>
#include <pango/pango-attributes.h>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>
#include <utility>
#include <vector>

namespace {

PangoFontMap* g_preloadedFontMap = nullptr; // adopted by the next initialize()
std::filesystem::path g_recordFontsFile;
constexpr std::size_t kMaxRecordedFonts = 48;

// Force grayscale AA only. The tinted fast path rasterizes to A8 coverage and
// tints in the shader (u_tint), which cannot carry per-channel subpixel/LCD
// coverage — so subpixel AA can't be honored regardless of Fontconfig.
// hint_style and hint_metrics are left at DEFAULT so the user's Fontconfig
// hinting settings apply. measure() and draw() stay consistent because both
// load fonts from this same shared PangoContext, not because of any specific
// option value. The font map caches fonts per option set, so preloadFonts() uses the same options.
void setGrayscaleFontOptions(PangoContext* context) {
  cairo_font_options_t* fontOptions = cairo_font_options_create();
  cairo_font_options_set_antialias(fontOptions, CAIRO_ANTIALIAS_GRAY);
  pango_cairo_context_set_font_options(context, fontOptions);
  cairo_font_options_destroy(fontOptions);
}

  constexpr Logger kLog("text");
  // Set on a layout whose paragraphs were cut to the line budget (see buildLayout).
  constexpr const char* kCutParagraphsKey = "desk-cut-paragraphs";

  // Byte offsets of the grapheme boundaries of `layout`'s text, the end included.
  std::vector<int> graphemeBounds(PangoLayout* layout) {
    const char* text = pango_layout_get_text(layout);
    int count = 0;
    const PangoLogAttr* attrs = pango_layout_get_log_attrs_readonly(layout, &count);
    std::vector<int> bounds;
    const char* at = text;
    for (int i = 0; i < count; ++i) {
      if (attrs[i].is_cursor_position) {
        bounds.push_back(static_cast<int>(at - text));
      }
      if (*at != '\0') {
        at = g_utf8_next_char(at);
      }
    }
    return bounds;
  }

  // Start and middle ellipsis cut here: Pango 1.59 leaves a blank glyph's advance beside its own ellipsis in those
  // modes. Keeps the lines before the budget's last line and fits the rest on that line around one U+2026; false
  // leaves the layout to Pango (fits already, right-to-left, or a newline in the rest).
  bool cutAroundEllipsis(PangoLayout* layout, std::string_view text, int maxLines, int maxWidth, bool middle) {
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
    if (pango_layout_get_line_count(layout) <= maxLines) {
      return true;
    }
    const auto start = static_cast<std::size_t>(pango_layout_get_line_readonly(layout, maxLines - 1)->start_index);
    const std::string_view kept = text.substr(0, start);
    const std::string_view rest = text.substr(start);
    if (rest.find_first_of("\r\n") != std::string_view::npos ||
        pango_find_base_dir(rest.data(), static_cast<int>(rest.size())) == PANGO_DIRECTION_RTL) {
      return false;
    }
    PangoLayout* probe = pango_layout_copy(layout);
    pango_layout_set_width(probe, -1);
    pango_layout_set_height(probe, -1);
    constexpr std::string_view kEllipsis = "\u2026";
    pango_layout_set_text(probe, kEllipsis.data(), static_cast<int>(kEllipsis.size()));
    int ellipsis = 0;
    pango_layout_get_size(probe, &ellipsis, nullptr);
    pango_layout_set_text(probe, rest.data(), static_cast<int>(rest.size()));
    int whole = 0;
    pango_layout_get_size(probe, &whole, nullptr);
    const std::vector<int> bounds = graphemeBounds(probe);
    const auto xAt = [&](int index) {
      PangoRectangle pos;
      pango_layout_index_to_pos(probe, index, &pos);
      return std::min(pos.x, pos.x + pos.width);
    };
    const int room = std::max(0, maxWidth - ellipsis);
    const int headRoom = middle ? room / 2 : 0;
    // Last bound whose x fits the head; first bound whose distance to the end fits the tail.
    std::size_t head = 0;
    for (std::size_t lo = 0, hi = bounds.size(); lo < hi;) {
      const std::size_t mid = (lo + hi) / 2;
      if (xAt(bounds[mid]) <= headRoom) {
        head = mid;
        lo = mid + 1;
      } else {
        hi = mid;
      }
    }
    const int tailRoom = room - xAt(bounds[head]);
    std::size_t tail = bounds.size() - 1;
    for (std::size_t lo = head, hi = bounds.size() - 1; lo <= hi;) {
      const std::size_t mid = (lo + hi) / 2;
      if (whole - xAt(bounds[mid]) <= tailRoom) {
        tail = mid;
        if (mid == 0) break;
        hi = mid - 1;
      } else {
        lo = mid + 1;
      }
    }
    g_object_unref(probe);
    std::string cut;
    // Kerning across the cut can still overflow by a pixel: drop a grapheme from the longer side until it fits.
    for (;;) {
      cut.assign(kept);
      cut.append(rest.substr(0, static_cast<std::size_t>(bounds[head])));
      cut.append(kEllipsis);
      cut.append(rest.substr(static_cast<std::size_t>(bounds[tail])));
      pango_layout_set_text(layout, cut.data(), static_cast<int>(cut.size()));
      if (pango_layout_get_line_count(layout) <= maxLines || (head == 0 && tail + 1 >= bounds.size())) {
        break;
      }
      if (tail + 1 < bounds.size() && (head == 0 || bounds.back() - bounds[tail] >= bounds[head])) {
        ++tail;
      } else {
        --head;
      }
    }
    g_object_set_data(G_OBJECT(layout), kCutParagraphsKey, GINT_TO_POINTER(1));
    return true;
  }

  // Cache keys can hold text drawn before a password field was masked again; wipe each one as it leaves the cache.
  // extract() keeps the bucket valid: wiping a key in place would change its hash.
  template <typename Map> void wipeAndClear(Map& map) {
    while (!map.empty()) {
      auto node = map.extract(map.begin());
      util::secureWipe(node.key().text);
    }
  }

  constexpr float kAxisAlignedEpsilon = 0.0001F;
  constexpr float kAtlasMaxPx = 96.0F; // device px font size; glyphs stay far below an atlas page

  inline std::uint32_t sizeKey(float value) { return std::bit_cast<std::uint32_t>(std::max(0.0F, value)); }

  inline std::uint32_t scaleKey(float value) { return std::bit_cast<std::uint32_t>(std::max(0.0F, value)); }

  bool isAxisAligned(const Mat3& transform) {
    return std::abs(transform.m[1]) <= kAxisAlignedEpsilon && std::abs(transform.m[3]) <= kAxisAlignedEpsilon;
  }

  float snapToBufferPixel(float value, float scale) {
    const float safeScale = std::max(1.0F, scale);
    return std::round(value * safeScale) / safeScale;
  }

  void hashCombine(std::size_t& seed, std::size_t v) { seed ^= v + 0x9E3779B97F4A7C15ULL + (seed << 12) + (seed >> 4); }

  // Fixed salt seeded into the text cache key hash. Most keys share identical
  // text/family and differ only in the small integral fields (size, scale,
  // maxLines), whose std::hash is near-identity and clusters adjacent buckets;
  // seeding from a non-trivial constant decorrelates the low bits.
  constexpr std::size_t kTextHashSalt = 0x7E4B2A9C5D3F8161ULL;

  std::size_t hashFont(const TextFont& font) {
    std::size_t seed = std::hash<std::string>{}(font.family);
    hashCombine(seed, std::hash<int>{}(static_cast<int>(font.weight)));
    hashCombine(seed, std::hash<std::string>{}(font.features));
    hashCombine(seed, std::hash<float>{}(font.tracking));
    hashCombine(seed, std::hash<float>{}(font.stroke));
    hashCombine(seed, std::hash<std::string>{}(font.variations));
    hashCombine(seed, std::hash<std::uint64_t>{}((std::uint64_t{font.gradientFrom} << 32U) | font.gradientTo));
    hashCombine(seed, std::hash<bool>{}(font.hangWraps));
    hashCombine(seed, std::hash<int>{}(font.tabWidth));
    hashCombine(seed, std::hash<float>{}(font.lineSpacing));
    hashCombine(seed, std::hash<int>{}(static_cast<int>(font.showWhitespace)));
    hashCombine(seed, std::hash<std::uint32_t>{}(font.whitespaceInk));
    return seed;
  }

  // The fields that only decide whitespace marks: no measurement depends on them.
  void dropMarkFields(TextFont& font) {
    font.showWhitespace = ShowWhitespace::None;
    font.whitespaceInk = 0;
  }

  // A shown space or tab: its cell and baseline in the text's layout pixels.
  struct WhitespaceMark {
    bool tab = false;
    bool rtl = false;
    float x0 = 0.0F;
    float x1 = 0.0F;
    float baseline = 0.0F;
  };

  // The marks of one layout (its top at `yPango` in the text): every space and tab for All, each line's trailing run
  // for Trailing. Positions come from the layout's own runs, so a mark never moves text.
  void collectWhitespaceMarks(PangoLayout* layout, int yPango, ShowWhitespace mode, std::vector<WhitespaceMark>& out) {
    if (mode == ShowWhitespace::None) {
      return;
    }
    const char* text = pango_layout_get_text(layout);
    const std::string_view view(text);
    std::vector<bool> shown(view.size(), false);
    const auto isBlank = [&](std::size_t i) { return view[i] == ' ' || view[i] == '\t'; };
    if (mode == ShowWhitespace::All) {
      for (std::size_t i = 0; i < view.size(); ++i) {
        shown[i] = isBlank(i);
      }
    } else {
      std::size_t lineStart = 0;
      while (lineStart <= view.size()) {
        std::size_t lineEnd = view.find_first_of("\r\n", lineStart);
        if (lineEnd == std::string_view::npos) {
          lineEnd = view.size();
        }
        for (std::size_t i = lineEnd; i > lineStart && isBlank(i - 1); --i) {
          shown[i - 1] = true;
        }
        lineStart = lineEnd + 1;
      }
    }
    PangoLayoutIter* iter = pango_layout_get_iter(layout);
    do {
      const PangoLayoutRun* run = pango_layout_iter_get_run_readonly(iter);
      if (run == nullptr) {
        continue;
      }
      PangoRectangle extents;
      pango_layout_iter_get_run_extents(iter, nullptr, &extents);
      const int base = run->item->offset;
      const int length = run->item->length;
      const float baseline = static_cast<float>(pango_layout_iter_get_baseline(iter) + yPango) / PANGO_SCALE;
      for (int byte = base; byte < base + length; ++byte) {
        if (!shown[static_cast<std::size_t>(byte)]) {
          continue;
        }
        int from = 0;
        int to = 0;
        pango_glyph_string_index_to_x(
            run->glyphs, const_cast<char*>(text + base), length, const_cast<PangoAnalysis*>(&run->item->analysis),
            byte - base, FALSE, &from
        );
        pango_glyph_string_index_to_x(
            run->glyphs, const_cast<char*>(text + base), length, const_cast<PangoAnalysis*>(&run->item->analysis),
            byte - base, TRUE, &to
        );
        out.push_back(WhitespaceMark{
            .tab = view[static_cast<std::size_t>(byte)] == '\t',
            .rtl = (run->item->analysis.level & 1U) != 0U,
            .x0 = static_cast<float>(extents.x + std::min(from, to)) / PANGO_SCALE,
            .x1 = static_cast<float>(extents.x + std::max(from, to)) / PANGO_SCALE,
            .baseline = baseline,
        });
      }
    } while (pango_layout_iter_next_run(iter));
    pango_layout_iter_free(iter);
  }

  // The font size of a layout in pixels.
  double layoutEmPx(PangoLayout* layout) {
    const PangoFontDescription* desc = pango_layout_get_font_description(layout);
    const double size = desc != nullptr ? static_cast<double>(pango_font_description_get_size(desc)) / PANGO_SCALE : 0.0;
    return size > 0.0 ? size : 10.0;
  }

  // The height of a layout's first row without line spacing, in Pango units.
  int firstRowHeight(PangoLayout* layout) {
    PangoRectangle logical;
    pango_layout_line_get_extents(pango_layout_get_line_readonly(layout, 0), nullptr, &logical);
    return logical.height;
  }

  // Pango spaces rows by the font's metrics height, which is not the row's own height on every Pango version (16 against
  // 17 px in 1.57), so the factor is rescaled to make each row `factor` times its natural height.
  void applyLineSpacing(PangoLayout* layout, float factor) {
    int metricsHeight = 0;
    pango_layout_line_get_height(pango_layout_get_line_readonly(layout, 0), &metricsHeight);
    const int rowHeight = firstRowHeight(layout);
    const double ratio = metricsHeight > 0 && rowHeight > 0 ? static_cast<double>(rowHeight) / metricsHeight : 1.0;
    pango_layout_set_line_spacing(layout, static_cast<float>(static_cast<double>(factor) * ratio));
  }

  // Coverage of the marks into `cr` (opaque black source): a dot per space, a line with an arrowhead per tab.
  void paintWhitespaceMarks(cairo_t* cr, const std::vector<WhitespaceMark>& marks, double em) {
    constexpr double kRise = 0.30;
    const double lineWidth = std::max(1.0, em * 0.06);
    const double radius = std::max(0.8, em * 0.07);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 1.0);
    cairo_set_line_width(cr, lineWidth);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
    for (const WhitespaceMark& mark : marks) {
      const double y = static_cast<double>(mark.baseline) - em * kRise;
      const double x0 = mark.x0;
      const double x1 = mark.x1;
      if (!mark.tab) {
        cairo_new_path(cr);
        cairo_arc(cr, (x0 + x1) / 2.0, y, radius, 0.0, 2.0 * std::numbers::pi);
        cairo_fill(cr);
        continue;
      }
      const double inset = std::min(em * 0.15, (x1 - x0) * 0.2);
      const double tail = mark.rtl ? x1 - inset : x0 + inset;
      const double tip = mark.rtl ? x0 + inset : x1 - inset;
      const double span = std::abs(tip - tail);
      if (span < lineWidth * 2.0) {
        continue;
      }
      const double dir = mark.rtl ? -1.0 : 1.0;
      const double head = std::min(em * 0.22, span * 0.5);
      cairo_new_path(cr);
      cairo_move_to(cr, tail, y);
      cairo_line_to(cr, tip, y);
      cairo_stroke(cr);
      cairo_move_to(cr, tip - dir * head, y - head);
      cairo_line_to(cr, tip, y);
      cairo_line_to(cr, tip - dir * head, y + head);
      cairo_stroke(cr);
    }
  }

  // Pack rgb into the top 24 bits; alpha is always forced to 0xFF so that
  // opacity animations on a mixed-content string (the RGBA emoji path) reuse
  // the same cache entry — the caller's alpha is applied at draw time via
  // u_opacity instead of being baked into the raster.
  std::uint32_t packColorRgb(const Color& c) {
    const auto clamp8 = [](float v) -> std::uint32_t {
      const float s = std::clamp(v, 0.0F, 1.0F);
      return static_cast<std::uint32_t>(s * 255.0F + 0.5F);
    };
    return (clamp8(c.r) << 24) | (clamp8(c.g) << 16) | (clamp8(c.b) << 8) | 0xFFU;
  }

  // Swap BGRA<->RGBA in place on a premultiplied ARGB32 Cairo surface buffer.
  void swizzleBgraToRgba(unsigned char* data, int width, int height, int stride) {
    for (int y = 0; y < height; ++y) {
      unsigned char* row = data + y * stride;
      for (int x = 0; x < width; ++x) {
        unsigned char* p = row + x * 4;
        std::swap(p[0], p[2]); // B <-> R; G and A unchanged
      }
    }
  }

  // Plain: one tint colours every glyph. ColorGlyphs: every glyph is a colour glyph (emoji) and no span sets a colour.
  // Mixed: colour glyphs with plain ones, or a markup foreground or background span; only an RGBA raster keeps them.
  enum class LayoutInk : std::uint8_t { Plain, ColorGlyphs, Mixed };

  LayoutInk layoutInk(const ShapedText& shaped) {
    bool color = false;
    bool plain = false;
    for (const auto& block : shaped.blocks) {
      for (GSList* line = pango_layout_get_lines_readonly(block.layout); line != nullptr; line = line->next) {
        for (GSList* run = static_cast<PangoLayoutLine*>(line->data)->runs; run != nullptr; run = run->next) {
          const auto* item = static_cast<PangoGlyphItem*>(run->data);
          for (GSList* attr = item->item->analysis.extra_attrs; attr != nullptr; attr = attr->next) {
            const PangoAttrType type = static_cast<PangoAttribute*>(attr->data)->klass->type;
            if (type == PANGO_ATTR_FOREGROUND || type == PANGO_ATTR_BACKGROUND) {
              return LayoutInk::Mixed;
            }
          }
          const auto* glyphs = item->glyphs;
          for (int i = 0; i < glyphs->num_glyphs; ++i) {
            if (glyphs->glyphs[i].glyph == PANGO_GLYPH_EMPTY) {
              continue;
            }
            (glyphs->glyphs[i].attr.is_color ? color : plain) = true;
          }
        }
      }
    }
    if (!color) {
      return LayoutInk::Plain;
    }
    return plain ? LayoutInk::Mixed : LayoutInk::ColorGlyphs;
  }

  struct VerticalExtents {
    float top = 0.0F;
    float bottom = 0.0F;
    bool valid = false;
  };

  VerticalExtents clippingExtentsFromFont(PangoFont* font, float unitToLogicalPx) {
    if (font == nullptr) {
      return {};
    }

    hb_font_t* hbFont = pango_font_get_hb_font(font);
    if (hbFont == nullptr) {
      return {};
    }

    hb_position_t ascent = 0;
    hb_position_t descent = 0;
    hb_ot_metrics_get_position_with_fallback(hbFont, HB_OT_METRICS_TAG_HORIZONTAL_CLIPPING_ASCENT, &ascent);
    hb_ot_metrics_get_position_with_fallback(hbFont, HB_OT_METRICS_TAG_HORIZONTAL_CLIPPING_DESCENT, &descent);

    const float top = -static_cast<float>(ascent) * unitToLogicalPx;
    const float bottom = std::abs(static_cast<float>(descent) * unitToLogicalPx);
    if (!std::isfinite(top) || !std::isfinite(bottom) || bottom - top <= 0.0F) {
      return {};
    }

    return VerticalExtents{.top = top, .bottom = bottom, .valid = true};
  }

  VerticalExtents clippingExtentsFromSingleLineRuns(PangoLayout* layout, float unitToLogicalPx) {
    if (layout == nullptr || pango_layout_get_line_count(layout) != 1) {
      return {};
    }

    VerticalExtents out;
    PangoLayoutIter* iter = pango_layout_get_iter(layout);
    if (iter == nullptr) {
      return {};
    }

    do {
      PangoLayoutRun* run = pango_layout_iter_get_run_readonly(iter);
      if (run == nullptr || run->item == nullptr || run->item->analysis.font == nullptr) {
        continue;
      }

      const VerticalExtents runExtents = clippingExtentsFromFont(run->item->analysis.font, unitToLogicalPx);
      if (!runExtents.valid) {
        continue;
      }

      if (!out.valid) {
        out = runExtents;
      } else {
        out.top = std::min(out.top, runExtents.top);
        out.bottom = std::max(out.bottom, runExtents.bottom);
      }
    } while (pango_layout_iter_next_run(iter));

    pango_layout_iter_free(iter);
    return out;
  }

  // The blocks' extents as one layout's: each block's rectangles moved down to its place.
  void extentsOf(const ShapedText& shaped, PangoRectangle* ink, PangoRectangle* logical) {
    const auto unite = [](PangoRectangle& into, PangoRectangle rect, bool first) {
      if (first) {
        into = rect;
        return;
      }
      const int right = std::max(into.x + into.width, rect.x + rect.width);
      const int bottom = std::max(into.y + into.height, rect.y + rect.height);
      into.x = std::min(into.x, rect.x);
      into.y = std::min(into.y, rect.y);
      into.width = right - into.x;
      into.height = bottom - into.y;
    };
    bool first = true;
    for (const auto& block : shaped.blocks) {
      PangoRectangle blockInk;
      PangoRectangle blockLogical;
      pango_layout_get_extents(block.layout, &blockInk, &blockLogical);
      blockInk.y += block.y;
      blockLogical.y += block.y;
      // An empty block has no ink; its zero rectangle at x 0 would widen the union.
      if (blockInk.width > 0 && blockInk.height > 0) {
        unite(*ink, blockInk, first || ink->width <= 0 || ink->height <= 0);
      } else if (first) {
        *ink = blockInk;
      }
      unite(*logical, blockLogical, first);
      first = false;
    }
  }

  // Every line of the shaped text in order, with its logical rectangle and baseline in the text's Pango units.
  template <typename Visit> bool forEachLine(const ShapedText& shaped, Visit&& visit) {
    for (const auto& block : shaped.blocks) {
      PangoLayoutIter* iter = pango_layout_get_iter(block.layout);
      bool more = true;
      do {
        PangoRectangle logical;
        pango_layout_iter_get_line_extents(iter, nullptr, &logical);
        logical.y += block.y;
        more = visit(pango_layout_iter_get_line_readonly(iter), logical, pango_layout_iter_get_baseline(iter) + block.y);
      } while (more && pango_layout_iter_next_line(iter));
      pango_layout_iter_free(iter);
      if (!more) {
        return false;
      }
    }
    return true;
  }

  // pango_layout_get_cursor_pos's strong caret for each byte offset, in the text's Pango units.
  std::vector<PangoRectangle> strongCarets(const ShapedText& shaped, const std::vector<std::size_t>& offsets) {
    std::vector<PangoRectangle> out(offsets.size());
    std::vector<std::size_t> order(offsets.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    if (!std::ranges::is_sorted(offsets)) {
      std::ranges::stable_sort(order, {}, [&offsets](std::size_t i) { return offsets[i]; });
    }
    std::vector<int> indices;
    std::vector<PangoRectangle> carets;
    std::size_t k = 0;
    for (std::size_t b = 0; b < shaped.blocks.size(); ++b) {
      const auto& block = shaped.blocks[b];
      const std::size_t next = b + 1 < shaped.blocks.size() ? static_cast<std::size_t>(shaped.blocks[b + 1].start)
                                                            : std::numeric_limits<std::size_t>::max();
      const auto length = static_cast<std::size_t>(std::strlen(pango_layout_get_text(block.layout)));
      const std::size_t first = k;
      indices.clear();
      for (; k < order.size() && offsets[order[k]] < next; ++k) {
        const std::size_t local = offsets[order[k]] - std::min(offsets[order[k]], static_cast<std::size_t>(block.start));
        indices.push_back(static_cast<int>(std::min(local, length)));
      }
      carets.resize(indices.size());
      pangoStrongCarets(block.layout, indices, carets);
      for (std::size_t i = 0; i < carets.size(); ++i) {
        carets[i].y += block.y;
        out[order[first + i]] = carets[i];
      }
    }
    return out;
  }

} // namespace

ShapedText::ShapedText(PangoLayout* layout) { blocks.push_back(Block{layout, 0, 0}); }

ShapedText::ShapedText(ShapedText&& other) noexcept : blocks(std::exchange(other.blocks, {})) {}

ShapedText& ShapedText::operator=(ShapedText&& other) noexcept {
  if (this != &other) {
    for (const auto& block : blocks) {
      g_object_unref(block.layout);
    }
    blocks = std::exchange(other.blocks, {});
  }
  return *this;
}

ShapedText::~ShapedText() {
  for (const auto& block : blocks) {
    g_object_unref(block.layout);
  }
}

// ── CacheKey equality/hash ──────────────────────────────────────────────────

bool CairoTextRenderer::CacheKey::operator==(const CacheKey& other) const noexcept {
  return sizeBits == other.sizeBits
      && scaleBits == other.scaleBits
      && maxWidthBits == other.maxWidthBits
      && maxLines == other.maxLines
      && align == other.align
      && ellipsize == other.ellipsize
      && colorRgba == other.colorRgba
      && blurBits == other.blurBits
      && useMarkup == other.useMarkup
      && text == other.text
      && font == other.font;
}

std::size_t CairoTextRenderer::CacheKeyHash::operator()(const CacheKey& k) const noexcept {
  std::size_t seed = kTextHashSalt;
  hashCombine(seed, std::hash<std::string>{}(k.text));
  hashCombine(seed, hashFont(k.font));
  hashCombine(seed, std::hash<std::uint32_t>{}(k.sizeBits));
  hashCombine(seed, std::hash<std::uint32_t>{}(k.maxWidthBits));
  hashCombine(seed, std::hash<std::uint32_t>{}(k.scaleBits));
  hashCombine(seed, std::hash<std::uint16_t>{}(k.maxLines));
  hashCombine(seed, std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(k.align)));
  hashCombine(seed, std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(k.ellipsize)));
  hashCombine(seed, std::hash<std::uint32_t>{}(k.colorRgba));
  hashCombine(seed, std::hash<std::uint32_t>{}(k.blurBits));
  hashCombine(seed, std::hash<bool>{}(k.useMarkup));
  return seed;
}

bool CairoTextRenderer::MetricsKey::operator==(const MetricsKey& other) const noexcept {
  return sizeBits == other.sizeBits
      && scaleBits == other.scaleBits
      && maxWidthBits == other.maxWidthBits
      && maxLines == other.maxLines
      && align == other.align
      && ellipsize == other.ellipsize
      && useMarkup == other.useMarkup
      && text == other.text
      && font == other.font;
}

std::size_t CairoTextRenderer::MetricsKeyHash::operator()(const MetricsKey& k) const noexcept {
  std::size_t seed = std::hash<std::string>{}(k.text);
  hashCombine(seed, hashFont(k.font));
  hashCombine(seed, std::hash<std::uint32_t>{}(k.sizeBits));
  hashCombine(seed, std::hash<std::uint32_t>{}(k.maxWidthBits));
  hashCombine(seed, std::hash<std::uint32_t>{}(k.scaleBits));
  hashCombine(seed, std::hash<std::uint16_t>{}(k.maxLines));
  hashCombine(seed, std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(k.align)));
  hashCombine(seed, std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(k.ellipsize)));
  hashCombine(seed, std::hash<bool>{}(k.useMarkup));
  return seed;
}

bool CairoTextRenderer::FontMetricsKey::operator==(const FontMetricsKey& other) const noexcept {
  return sizeBits == other.sizeBits && scaleBits == other.scaleBits && font == other.font;
}

std::size_t CairoTextRenderer::FontMetricsKeyHash::operator()(const FontMetricsKey& k) const noexcept {
  std::size_t seed = hashFont(k.font);
  hashCombine(seed, std::hash<std::uint32_t>{}(k.sizeBits));
  hashCombine(seed, std::hash<std::uint32_t>{}(k.scaleBits));
  return seed;
}

// ── Lifecycle ───────────────────────────────────────────────────────────────

CairoTextRenderer::CairoTextRenderer()
    : m_cache(
          {.entries = 512, .bytes = 32 * 1024 * 1024}, [](const CacheEntry& e) { return e.bytes; },
          [this](CacheKey& key, CacheEntry& entry) { releaseEntry(key, entry, true); }
      ) {}

CairoTextRenderer::~CairoTextRenderer() { cleanup(); }

void CairoTextRenderer::initialize(RenderBackend* backend, TextureManager* textures) {
  m_backend = backend;
  m_textureManager = textures;

  if (FcInit()) {
    m_fontConfigInitialized = true;
  } else {
    kLog.warn("fontconfig initialization failed");
  }

  if (cairo_version() < CAIRO_VERSION_ENCODE(1, 18, 0)) {
    kLog.warn("cairo version {} (<1.18): COLR v1 color emoji will not render", cairo_version_string());
  }

  m_fontMap = std::exchange(g_preloadedFontMap, nullptr);
  if (m_fontMap == nullptr) {
    m_fontMap = pango_cairo_font_map_new();
  }
  m_pangoContext = pango_font_map_create_context(m_fontMap);
  pango_context_set_base_dir(m_pangoContext, m_baseDirRtl ? PANGO_DIRECTION_RTL : PANGO_DIRECTION_LTR);

  setGrayscaleFontOptions(m_pangoContext);


  m_metricsCache.max_load_factor(1.0F);
  m_metricsCache.reserve(kMaxMetricsEntries + 16);

  m_fontMetricsCache.max_load_factor(1.0F);
  m_fontMetricsCache.reserve(kMaxFontMetricsEntries + 16);
}

void CairoTextRenderer::preloadFonts(const std::vector<std::filesystem::path>& files) {
  FcInit();
  g_preloadedFontMap = pango_cairo_font_map_new();
  PangoContext* context = pango_font_map_create_context(g_preloadedFontMap);
  setGrayscaleFontOptions(context);
  for (const auto& file : files) {
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
      PangoFontDescription* desc = pango_font_description_from_string(line.c_str());
      PangoLayout* layout = pango_layout_new(context);
      pango_layout_set_font_description(layout, desc);
      pango_layout_set_text(layout, "Aa 0123", -1);
      pango_layout_get_pixel_extents(layout, nullptr, nullptr);
      g_object_unref(layout);
      pango_font_description_free(desc);
    }
  }
  g_object_unref(context);
}

void CairoTextRenderer::recordFontsTo(std::filesystem::path file) { g_recordFontsFile = std::move(file); }

void CairoTextRenderer::cleanup() {
  if (!m_recordedFonts.empty()) {
    std::string text;
    for (const auto& font : m_recordedFonts) {
      text += font + '\n';
    }
    // Runs at exit, after the loop stopped.
    andromeda::writeFileReplacing(g_recordFontsFile, text);
    m_recordedFonts.clear();
  }
  clearCaches();

  if (m_pangoContext != nullptr) {
    g_object_unref(m_pangoContext);
    m_pangoContext = nullptr;
  }
  if (m_fontMap != nullptr) {
    g_object_unref(m_fontMap);
    m_fontMap = nullptr;
  }
  if (m_fontConfigInitialized) {
    FcFini();
    m_fontConfigInitialized = false;
  }
  m_backend = nullptr;
  m_textureManager = nullptr;
}

void CairoTextRenderer::clearCaches() {
  releaseTransient();
  m_cache.clear();
  wipeAndClear(m_metricsCache);
  m_fontMetricsCache.clear();
  m_spaceAdvanceCache.clear();
  dropShaped(m_shaped);
  dropShaped(m_shapedOld);
  m_shapedLayouts = 0;
  if (m_backend != nullptr) {
    m_backend->flushBatches();
  }
  m_atlas.clear(m_textureManager);
  m_colorAtlas.clear(m_textureManager);
}

void CairoTextRenderer::invalidateGlyphTextures() {
  m_cache.clear();
  if (m_backend != nullptr) {
    m_backend->flushBatches();
  }
  m_atlas.clear(m_textureManager);
  m_colorAtlas.clear(m_textureManager);
}

bool CairoTextRenderer::holdsText(std::string_view text) const {
  bool held = false;
  m_cache.forEach([&](const CacheKey& key, const CacheEntry&) { held = held || key.text == text; });
  return held
      || std::ranges::any_of(m_metricsCache, [&](const auto& entry) { return entry.first.text == text; });
}

void CairoTextRenderer::releaseTransient() {
  if (const std::uint64_t epoch = s_textEpoch.load(std::memory_order_relaxed); epoch != m_textEpoch) {
    m_textEpoch = epoch;
    clearCaches(); // runs this function again with the epoch current
    return;
  }
  for (auto& entry : m_transient) {
    for (auto* tiles : {&entry.tiles, &entry.markTiles}) {
      for (auto& tile : *tiles) {
        if (m_textureManager != nullptr) {
          m_textureManager->unload(tile.texture);
        }
      }
    }
  }
  m_transient.clear();
  dropShaped(m_shapedOld);
  std::swap(m_shaped, m_shapedOld);
  m_shapedLayouts = 0;
}

void CairoTextRenderer::dropShaped(ShapedMap& map) { map.clear(); }

CairoTextRenderer::Shaped CairoTextRenderer::takeShaped(const MetricsKey& key) {
  for (ShapedMap* map : {&m_shaped, &m_shapedOld}) {
    if (auto it = map->find(key); it != map->end()) {
      Shaped shaped = std::move(it->second);
      map->erase(it);
      if (map == &m_shaped) {
        m_shapedLayouts -= shaped.blocks.size();
      }
      return shaped;
    }
  }
  return {};
}

void CairoTextRenderer::abandonGlyphTextures() noexcept {
  m_transient.clear();
  m_cache.clear([this](CacheKey& key, CacheEntry& entry) { releaseEntry(key, entry, false); });
  m_atlas.abandon();
  m_colorAtlas.abandon();
}

void CairoTextRenderer::setFontFamily(std::string family) {
  if (family.empty()) {
    family = "sans-serif";
  }
  if (m_fontFamily == family) {
    return;
  }
  m_fontFamily = std::move(family);
  text::invalidateFontWeightCatalogCache();
  clearCaches();
}

void CairoTextRenderer::setTextScale(float scale) {
  if (m_textScale == scale) {
    return;
  }
  m_textScale = scale;
  clearCaches();
}

void CairoTextRenderer::setBaseDirection(bool rtl) {
  if (m_baseDirRtl == rtl) {
    return;
  }
  m_baseDirRtl = rtl;
  if (m_pangoContext != nullptr) {
    pango_context_set_base_dir(m_pangoContext, rtl ? PANGO_DIRECTION_RTL : PANGO_DIRECTION_LTR);
  }
  clearCaches();
}

void CairoTextRenderer::notifyFontConfigChanged() {
  text::invalidateFontWeightCatalogCache();
  if (m_fontMap != nullptr && PANGO_IS_FC_FONT_MAP(m_fontMap)) {
    // Pango loads its own FcConfig; FcConfigAppFontAddFile adds app fonts to the current one, so point the map at it.
    pango_fc_font_map_set_config(PANGO_FC_FONT_MAP(m_fontMap), FcConfigGetCurrent());
    // The same FcConfig changed in place: set_config then drops only the font list, not the family cache, and Pango
    // 1.57 (Ubuntu 26.04) crashes in ensure_faces on a font whose family the stale cache lacks.
    pango_fc_font_map_config_changed(PANGO_FC_FONT_MAP(m_fontMap));
  }
  clearCaches();
}

void CairoTextRenderer::maybeSyncFontConfig() {
  const std::uint64_t generation = text::fontConfigGeneration();
  if (generation == m_syncedFontGeneration) {
    return;
  }
  m_syncedFontGeneration = generation;
  notifyFontConfigChanged();
}

// ── Layout construction ─────────────────────────────────────────────────────

PangoFontDescription* CairoTextRenderer::newFontDescription(const TextFont& font, float rasterSize, float opsz) const {
  PangoFontDescription* desc = pango_font_description_new();
  pango_font_description_set_family(desc, font.family.empty() ? m_fontFamily.c_str() : font.family.c_str());
  pango_font_description_set_weight(desc, static_cast<PangoWeight>(font.weight));
  pango_font_description_set_absolute_size(desc, static_cast<double>(rasterSize) * PANGO_SCALE);
  // Fonts without an opsz axis ignore the variation. The axis is pinned to the logical size, never the renderer's pick.
  std::string axes = std::format("opsz={:.2f}", std::clamp(opsz, 14.0F, 32.0F));
  if (!font.variations.empty()) {
    axes += "," + font.variations;
  }
  pango_font_description_set_variations(desc, axes.c_str());
  if (!g_recordFontsFile.empty() && m_recordedFonts.size() < kMaxRecordedFonts) {
    char* name = pango_font_description_to_string(desc);
    if (!std::ranges::contains(m_recordedFonts, std::string_view(name))) {
      m_recordedFonts.emplace_back(name);
    }
    g_free(name);
  }
  return desc;
}

int CairoTextRenderer::spaceAdvance(float contentScale, float fontSize, const TextFont& font) const {
  FontMetricsKey key;
  key.font = font;
  key.font.tabWidth = 0;
  key.font.lineSpacing = 0.0F;
  dropMarkFields(key.font);
  key.sizeBits = sizeKey(fontSize);
  key.scaleBits = scaleKey(contentScale);
  if (auto it = m_spaceAdvanceCache.find(key); it != m_spaceAdvanceCache.end()) {
    return it->second;
  }
  PangoLayout* layout = pango_layout_new(m_pangoContext);
  PangoFontDescription* desc = newFontDescription(font, std::max(1.0F, fontSize * contentScale), fontSize);
  pango_layout_set_font_description(layout, desc);
  pango_font_description_free(desc);
  pango_layout_set_text(layout, " ", 1);
  PangoRectangle logical;
  pango_layout_get_extents(layout, nullptr, &logical);
  g_object_unref(layout);
  if (m_spaceAdvanceCache.size() >= kMaxFontMetricsEntries) {
    m_spaceAdvanceCache.clear();
  }
  m_spaceAdvanceCache.emplace(std::move(key), logical.width);
  return logical.width;
}

PangoLayout* CairoTextRenderer::buildLayout(
    float contentScale, std::string_view text, float fontSize, const TextFont& font, float maxWidthPxScaled,
    int maxLines, TextAlign align, TextEllipsize ellipsize, bool useMarkup
) const {
  const PangoEllipsizeMode pangoEllipsize = ellipsize == TextEllipsize::Start ? PANGO_ELLIPSIZE_START
      : ellipsize == TextEllipsize::Middle                                    ? PANGO_ELLIPSIZE_MIDDLE
                                                                              : PANGO_ELLIPSIZE_END;
  PangoLayout* layout = pango_layout_new(m_pangoContext);

  PangoFontDescription* desc = newFontDescription(font, std::max(1.0F, fontSize * contentScale), fontSize);
  pango_layout_set_font_description(layout, desc);
  pango_font_description_free(desc);

  if (useMarkup) {
    pango_layout_set_markup(layout, text.data(), static_cast<int>(text.size()));
  } else {
    pango_layout_set_text(layout, text.data(), static_cast<int>(text.size()));
  }

  // Honor embedded newlines as real line breaks (notifications etc. pre-wrap
  // into '\n'-separated lines). Leaving single_paragraph_mode off lets Pango
  // treat each '\n' as its own paragraph instead of collapsing to one line.
  //
  // maxLines is the line budget: >0 caps the layout to that many lines and
  // ellipsizes the overflow; 0 means "as many lines as the content needs" (a
  // label box-centered in a constrained container wraps freely). The ellipsis
  // only appears when the content exceeds an explicit budget.
  //
  // kHardMaxLines is a safety backstop so a pathological caller (or a runaway
  // log-style payload) can't ask Pango to shape tens of thousands of lines and
  // blow up memory / GL textures. Higher than any real UI needs, so unlimited
  // wrap never reaches it in practice.
  constexpr int kHardMaxLines = 500;
  if (!font.features.empty() || maxWidthPxScaled > 0.0F || font.tracking != 0.0F) {
    PangoAttrList* existingAttrs = pango_layout_get_attributes(layout);
    PangoAttrList* attrs = existingAttrs != nullptr ? pango_attr_list_copy(existingAttrs) : pango_attr_list_new();
    if (!font.features.empty()) {
      PangoAttribute* featureAttr = pango_attr_font_features_new(font.features.c_str());
      featureAttr->start_index = 0;
      featureAttr->end_index = PANGO_ATTR_INDEX_TO_TEXT_END;
      pango_attr_list_insert(attrs, featureAttr);
    }
    if (font.tracking != 0.0F) {
      const int spacing = static_cast<int>(std::lround(font.tracking * fontSize * contentScale * PANGO_SCALE));
      PangoAttribute* letterSpacing = pango_attr_letter_spacing_new(spacing);
      letterSpacing->start_index = 0;
      letterSpacing->end_index = PANGO_ATTR_INDEX_TO_TEXT_END;
      pango_attr_list_insert(attrs, letterSpacing);
    }
    if (maxWidthPxScaled > 0.0F) {
      // Avoid Pango inserting hyphens at intra-word line breaks (looks like stray "-" in wrapped UI text).
      PangoAttribute* hyphens = pango_attr_insert_hyphens_new(FALSE);
      hyphens->start_index = 0;
      hyphens->end_index = PANGO_ATTR_INDEX_TO_TEXT_END;
      pango_attr_list_insert(attrs, hyphens);
    }
    pango_layout_set_attributes(layout, attrs);
    pango_attr_list_unref(attrs);
  }

  if (maxWidthPxScaled > 0.0F) {
    const int lineBudget = maxLines > 0 ? std::min(maxLines, kHardMaxLines) : kHardMaxLines;
    pango_layout_set_width(layout, static_cast<int>(maxWidthPxScaled * PANGO_SCALE));
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_height(layout, -lineBudget);
    pango_layout_set_ellipsize(layout, pangoEllipsize);
  } else {
    pango_layout_set_width(layout, -1);
    if (maxLines > 0) {
      const int lineBudget = std::min(maxLines, kHardMaxLines);
      pango_layout_set_height(layout, -lineBudget);
      pango_layout_set_ellipsize(layout, pangoEllipsize);
    }
  }

  if (font.tabWidth > 0) {
    const int advance = spaceAdvance(contentScale, fontSize, font);
    if (advance > 0) {
      PangoTabArray* tabs = pango_tab_array_new(1, FALSE);
      pango_tab_array_set_tab(tabs, 0, PANGO_TAB_LEFT, advance * font.tabWidth);
      pango_layout_set_tabs(layout, tabs);
      pango_tab_array_free(tabs);
    }
  }

  if (font.lineSpacing > 0.0F) {
    applyLineSpacing(layout, font.lineSpacing);
  }

  PangoAlignment pangoAlign = PANGO_ALIGN_LEFT;
  if (align == TextAlign::Center) {
    pangoAlign = PANGO_ALIGN_CENTER;
  } else if (align == TextAlign::End) {
    pangoAlign = PANGO_ALIGN_RIGHT;
  }
  pango_layout_set_alignment(layout, pangoAlign);

  if (pangoEllipsize != PANGO_ELLIPSIZE_END && maxWidthPxScaled > 0.0F && maxLines > 0 && !useMarkup &&
      !cutAroundEllipsis(layout, text, std::min(maxLines, kHardMaxLines),
                         static_cast<int>(maxWidthPxScaled * PANGO_SCALE), pangoEllipsize == PANGO_ELLIPSIZE_MIDDLE)) {
    pango_layout_set_ellipsize(layout, pangoEllipsize);
  }

  // A negative height caps the lines of each paragraph, not of the text: past the budget, the text stops after the
  // last line that fits and ends with an ellipsis, so a multi-line string keeps a one-line label one line.
  if (maxLines > 0 && !useMarkup && pango_layout_get_line_count(layout) > maxLines) {
    const PangoLayoutLine* next = pango_layout_get_line_readonly(layout, std::min(maxLines, kHardMaxLines));
    std::string cut(text.substr(0, static_cast<std::size_t>(next->start_index)));
    while (!cut.empty() && (cut.back() == '\n' || cut.back() == '\r')) {
      cut.pop_back();
    }
    cut += "\u2026";
    pango_layout_set_text(layout, cut.data(), static_cast<int>(cut.size()));
    // Pango does not count this cut as its own ellipsis; metricsFromLayout reads the mark.
    g_object_set_data(G_OBJECT(layout), kCutParagraphsKey, GINT_TO_POINTER(1));
  }

  return layout;
}

CairoTextRenderer::Shaped CairoTextRenderer::shape(
    float contentScale, std::string_view text, float fontSize, const TextFont& font, float maxWidthPxScaled,
    int maxLines, TextAlign align, TextEllipsize ellipsize, bool useMarkup
) const {
  PangoLayout* whole =
      buildLayout(contentScale, text, fontSize, font, maxWidthPxScaled, maxLines, align, ellipsize, useMarkup);
  if (!font.hangWraps || maxWidthPxScaled <= 0.0F || maxLines != 0 || align != TextAlign::Start) {
    return Shaped(whole);
  }
  // Hangs are planned before any shaping (an indent set after shaping drops the lines and shapes again): a
  // paragraph's hang is the width of its leading blanks, measured once per distinct prefix on a probe layout that
  // keeps only the text-wide attributes (font features, tracking).
  const std::string_view plain = pango_layout_get_text(whole);
  const int cap = static_cast<int>(maxWidthPxScaled * PANGO_SCALE / 2.0F);
  // Layouts made here copy whole's settings from a copy without its text and attributes, made once.
  PangoLayout* bare = nullptr;
  const auto settingsCopy = [&] {
    if (bare == nullptr) {
      bare = pango_layout_copy(whole);
      pango_layout_set_text(bare, "", 0);
      pango_layout_set_attributes(bare, nullptr);
    }
    return pango_layout_copy(bare);
  };
  PangoLayout* probe = nullptr;
  std::vector<std::pair<std::string_view, int>> widths;
  const auto prefixWidth = [&](std::string_view prefix) {
    for (const auto& [seen, width] : widths) {
      if (seen == prefix) {
        return width;
      }
    }
    if (probe == nullptr) {
      probe = settingsCopy();
      pango_layout_set_width(probe, -1);
      PangoAttrList* global = pango_attr_list_new();
      if (PangoAttrList* attrs = pango_layout_get_attributes(whole); attrs != nullptr) {
        GSList* spans = pango_attr_list_get_attributes(attrs);
        for (GSList* link = spans; link != nullptr; link = link->next) {
          auto* span = static_cast<PangoAttribute*>(link->data);
          if (span->start_index == 0 && span->end_index == PANGO_ATTR_INDEX_TO_TEXT_END) {
            pango_attr_list_insert(global, span);
            link->data = nullptr;
          }
        }
        g_slist_free_full(spans, [](gpointer span) {
          if (span != nullptr) {
            pango_attribute_destroy(static_cast<PangoAttribute*>(span));
          }
        });
      }
      pango_layout_set_attributes(probe, global);
      pango_attr_list_unref(global);
    }
    pango_layout_set_text(probe, prefix.data(), static_cast<int>(prefix.size()));
    PangoRectangle logical;
    pango_layout_get_extents(probe, nullptr, &logical);
    widths.emplace_back(prefix, logical.width);
    return logical.width;
  };
  struct Run {
    int start = 0; // first byte of the run's first paragraph
    int cut = 0;   // end of the text before it, short of the paragraph separator
    int hang = 0;
  };
  std::vector<Run> runs;
  for (int start = 0, cut = 0;;) {
    const auto rest = static_cast<int>(plain.size()) - start;
    int delimiter = rest;
    int next = rest;
    pango_find_paragraph_boundary(plain.data() + start, rest, &delimiter, &next);
    const auto end = static_cast<std::size_t>(start + delimiter);
    const std::size_t body = std::min(plain.find_first_not_of(" \t", static_cast<std::size_t>(start)), end);
    // A blank paragraph joins the run it sits in.
    if (body < end) {
      const auto from = static_cast<std::size_t>(start);
      const int hang = body == from ? 0 : std::clamp(prefixWidth(plain.substr(from, body - from)), 0, cap);
      if (runs.empty() || runs.back().hang != hang) {
        runs.push_back(runs.empty() ? Run{0, 0, hang} : Run{start, cut, hang});
      }
    }
    cut = static_cast<int>(end);
    if (next >= rest) {
      break;
    }
    start += next;
  }
  if (probe != nullptr) {
    g_object_unref(probe);
  }
  if (runs.size() <= 1) {
    if (bare != nullptr) {
      g_object_unref(bare);
    }
    if (!runs.empty() && runs.front().hang != 0) {
      pango_layout_set_indent(whole, -runs.front().hang);
    }
    return Shaped(whole);
  }

  // One layout per run: a layout hangs all of its paragraphs by one width (pango_layout_set_indent).
  std::vector<int> begins(runs.size());
  std::vector<int> ends(runs.size());
  std::vector<PangoAttrList*> lists(runs.size());
  for (std::size_t i = 0; i < runs.size(); ++i) {
    begins[i] = runs[i].start;
    ends[i] = i + 1 < runs.size() ? runs[i + 1].cut : static_cast<int>(plain.size());
    lists[i] = pango_attr_list_new();
  }
  // Each span goes to the blocks it overlaps, in start order, so every list only appends.
  PangoAttrList* attrs = pango_layout_get_attributes(whole);
  GSList* spans = attrs != nullptr ? pango_attr_list_get_attributes(attrs) : nullptr;
  for (const GSList* link = spans; link != nullptr; link = link->next) {
    const auto* span = static_cast<const PangoAttribute*>(link->data);
    const int spanFrom = static_cast<int>(std::min<guint>(span->start_index, INT_MAX));
    const int spanTo = static_cast<int>(std::min<guint>(span->end_index, INT_MAX));
    auto i = static_cast<std::size_t>(std::ranges::upper_bound(begins, spanFrom) - begins.begin());
    for (i = i == 0 ? 0 : i - 1; i < runs.size() && begins[i] < spanTo; ++i) {
      const int from = std::max(spanFrom, begins[i]);
      const int to = std::min(spanTo, ends[i]);
      if (from >= to) {
        continue;
      }
      PangoAttribute* copy = pango_attribute_copy(span);
      copy->start_index = static_cast<guint>(from - begins[i]);
      copy->end_index = static_cast<guint>(to - begins[i]);
      pango_attr_list_insert(lists[i], copy);
    }
  }
  g_slist_free_full(spans, reinterpret_cast<GDestroyNotify>(pango_attribute_destroy));
  Shaped shaped;
  int y = 0;
  for (std::size_t i = 0; i < runs.size(); ++i) {
    const int begin = begins[i];
    PangoLayout* layout = settingsCopy();
    pango_layout_set_text(layout, plain.data() + begin, ends[i] - begin);
    pango_layout_set_attributes(layout, lists[i]);
    pango_attr_list_unref(lists[i]);
    pango_layout_set_indent(layout, -runs[i].hang);
    // Pango spaces a layout's lines after the first, so a block's first line takes the factor's extra here.
    if (i > 0 && font.lineSpacing > 0.0F && pango_layout_get_line_count(layout) > 0) {
      y += static_cast<int>(std::lround(static_cast<double>(font.lineSpacing - 1.0F) * firstRowHeight(layout)));
    }
    shaped.blocks.push_back(Shaped::Block{layout, begin, y});
    PangoRectangle logical;
    pango_layout_get_extents(layout, nullptr, &logical);
    y += logical.height;
  }
  g_object_unref(bare);
  g_object_unref(whole);
  return shaped;
}

CairoTextRenderer::TextMetrics CairoTextRenderer::metricsFromLayout(float contentScale, const Shaped& shaped) const {
  PangoLayout* layout = shaped.blocks.front().layout;
  PangoRectangle ink;
  PangoRectangle logical;
  extentsOf(shaped, &ink, &logical);
  const int baselinePango = pango_layout_get_baseline(layout);

  const float invScale = 1.0F / contentScale;
  const float pscale = 1.0F / static_cast<float>(PANGO_SCALE);

  const float width = static_cast<float>(logical.width) * pscale * invScale;

  // Pango logical rect y is 0 at top of layout box; baseline is offset from top.
  const float ascent = static_cast<float>(baselinePango - logical.y) * pscale * invScale;
  const float descent = static_cast<float>(logical.height - (baselinePango - logical.y)) * pscale * invScale;
  const float inkTop = static_cast<float>(ink.y - baselinePango) * pscale * invScale;
  const float inkBottom = static_cast<float>(ink.y + ink.height - baselinePango) * pscale * invScale;
  const float inkLeft = static_cast<float>(ink.x) * pscale * invScale;
  const float inkRight = static_cast<float>(ink.x + ink.width) * pscale * invScale;
  const auto stableExtents = shaped.blocks.size() == 1 ? clippingExtentsFromSingleLineRuns(layout, pscale * invScale)
                                                       : VerticalExtents{};

  TextMetrics m;
  m.width = width;
  m.left = 0.0F;
  m.right = width;
  m.top = stableExtents.valid ? std::min(stableExtents.top, -ascent) : -ascent;
  m.bottom = stableExtents.valid ? std::max(stableExtents.bottom, descent) : descent;
  m.inkTop = inkTop;
  m.inkBottom = inkBottom;
  m.inkLeft = inkLeft;
  m.inkRight = inkRight;
  m.lineCount = 0;
  m.ellipsized = false;
  for (const auto& block : shaped.blocks) {
    m.lineCount += pango_layout_get_line_count(block.layout);
    m.ellipsized = m.ellipsized || pango_layout_is_ellipsized(block.layout) != FALSE
                   || g_object_get_data(G_OBJECT(block.layout), kCutParagraphsKey) != nullptr;
  }
  // Whole raster pixels, as rasterizeLayout's blockLeftPx.
  m.alignOffsetX = static_cast<float>(logical.x / PANGO_SCALE) * invScale;
  return m;
}

// ── measure / truncate ──────────────────────────────────────────────────────

CairoTextRenderer::TextMetrics CairoTextRenderer::measure(
    float contentScale, std::string_view text, float fontSize, const TextFont& font, float maxWidth, int maxLines,
    TextAlign align, TextEllipsize ellipsize, bool useMarkup
) {
  fontSize *= m_textScale;
  maybeSyncFontConfig();
  if (m_pangoContext == nullptr || text.empty()) {
    return {};
  }

  if (!m_caching) {
    return metricsFromLayout(
        contentScale,
        shape(contentScale, text, fontSize, font, maxWidth * contentScale, maxLines, align, ellipsize, useMarkup)
    );
  }
  MetricsKey key;
  key.text.assign(text);
  key.font = font;
  key.sizeBits = sizeKey(fontSize);
  key.maxWidthBits = sizeKey(std::max(0.0F, maxWidth));
  key.scaleBits = scaleKey(contentScale);
  key.maxLines = static_cast<std::uint16_t>(std::max(0, maxLines));
  key.align = align;
  key.ellipsize = ellipsize;
  key.useMarkup = useMarkup;

  auto it = m_metricsCache.find(key);
  if (it != m_metricsCache.end()) {
    return it->second;
  }

  Shaped shaped =
      shape(contentScale, text, fontSize, font, maxWidth * contentScale, maxLines, align, ellipsize, useMarkup);
  const auto metrics = metricsFromLayout(contentScale, shaped);
  if (const std::size_t layouts = shaped.blocks.size();
      m_shaped.empty() || m_shapedLayouts + layouts <= kMaxShapedLayouts) {
    if (m_shaped.try_emplace(key, std::move(shaped)).second) {
      m_shapedLayouts += layouts;
    }
  }

  if (m_metricsCache.size() >= kMaxMetricsEntries) {
    wipeAndClear(m_metricsCache);
  }
  m_metricsCache.emplace(std::move(key), metrics);
  return metrics;
}

CairoTextRenderer::TextMetrics
CairoTextRenderer::measureFont(float contentScale, float fontSize, const TextFont& font) const {
  fontSize *= m_textScale;
  if (m_pangoContext == nullptr) {
    return {};
  }

  FontMetricsKey cacheKey;
  cacheKey.font = font;
  cacheKey.sizeBits = sizeKey(fontSize);
  cacheKey.scaleBits = scaleKey(contentScale);
  if (auto it = m_fontMetricsCache.find(cacheKey); it != m_fontMetricsCache.end()) {
    return it->second;
  }

  PangoFontDescription* desc = newFontDescription(font, std::max(1.0F, fontSize * contentScale), fontSize);

  PangoFontMetrics* metrics = pango_context_get_metrics(m_pangoContext, desc, pango_language_get_default());
  if (metrics == nullptr) {
    pango_font_description_free(desc);
    return {};
  }

  const float invScale = 1.0F / contentScale;
  const float pscale = 1.0F / static_cast<float>(PANGO_SCALE);
  const float ascent = static_cast<float>(pango_font_metrics_get_ascent(metrics)) * pscale * invScale;
  const float descent = static_cast<float>(pango_font_metrics_get_descent(metrics)) * pscale * invScale;
  pango_font_metrics_unref(metrics);

  TextMetrics out;
  out.top = -ascent;
  out.bottom = descent;

  PangoFont* pangoFont = pango_context_load_font(m_pangoContext, desc);
  if (pangoFont != nullptr) {
    const auto stableExtents = clippingExtentsFromFont(pangoFont, pscale * invScale);
    if (stableExtents.valid) {
      out.top = stableExtents.top;
      out.bottom = stableExtents.bottom;
    }
    g_object_unref(pangoFont);
  }

  // Cap height = measured ink of a flat-topped capital, not the font's declared
  // OS/2 value (which is unreliable across fonts).
  PangoLayout* capLayout = pango_layout_new(m_pangoContext);
  pango_layout_set_font_description(capLayout, desc);
  pango_layout_set_text(capLayout, "H", 1);
  PangoRectangle capInk;
  pango_layout_get_extents(capLayout, &capInk, nullptr);
  const int capBaseline = pango_layout_get_baseline(capLayout);
  const float capHeight = static_cast<float>(capBaseline - capInk.y) * pscale * invScale;
  out.capHeight = std::isfinite(capHeight) && capHeight > 0.0F ? capHeight : 0.0F;
  g_object_unref(capLayout);

  pango_font_description_free(desc);

  if (m_fontMetricsCache.size() >= kMaxFontMetricsEntries) {
    m_fontMetricsCache.clear();
  }
  m_fontMetricsCache.emplace(cacheKey, out);
  return out;
}

void CairoTextRenderer::measureCursorStops(
    float contentScale, std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets,
    std::vector<float>& outStops, const TextFont& font
) {
  fontSize *= m_textScale;
  maybeSyncFontConfig();
  outStops.clear();
  outStops.reserve(byteOffsets.size());

  if (byteOffsets.empty()) {
    return;
  }
  if (m_pangoContext == nullptr || text.empty()) {
    outStops.resize(byteOffsets.size(), 0.0F);
    return;
  }

  const Shaped shaped(buildLayout(contentScale, text, fontSize, font, 0.0F, 0, TextAlign::Start));
  const float toLogical = 1.0F / (contentScale * static_cast<float>(PANGO_SCALE));
  for (const PangoRectangle& caret : strongCarets(shaped, byteOffsets)) {
    outStops.push_back(static_cast<float>(caret.x) * toLogical);
  }
}

void CairoTextRenderer::measureCursorStopsWrapped(
    float contentScale, std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets,
    float maxWidth, std::vector<TextCursorStop>& outStops, const TextFont& font
) {
  fontSize *= m_textScale;
  maybeSyncFontConfig();
  outStops.clear();
  outStops.reserve(byteOffsets.size());

  if (byteOffsets.empty()) {
    return;
  }
  const float fallbackHeight = fontSize > 0.0F ? fontSize : 1.0F;
  if (m_pangoContext == nullptr || text.empty()) {
    outStops.resize(byteOffsets.size(), TextCursorStop{0.0F, 0.0F, fallbackHeight});
    return;
  }

  // Same layout parameters as the draw path for a wrapping maxLines=0 text
  // node, so caret geometry matches rendered pixels.
  const Shaped shaped = shape(contentScale, text, fontSize, font, maxWidth * contentScale, 0, TextAlign::Start);
  const float toLogical = 1.0F / (contentScale * static_cast<float>(PANGO_SCALE));
  for (const PangoRectangle& caret : strongCarets(shaped, byteOffsets)) {
    outStops.push_back(
        TextCursorStop{
            static_cast<float>(caret.x) * toLogical,
            static_cast<float>(caret.y) * toLogical,
            static_cast<float>(caret.height) * toLogical,
        }
    );
  }
}

void CairoTextRenderer::measureCharSpans(
    float contentScale, std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets,
    std::vector<TextCharSpan>& outSpans, const TextFont& font
) {
  fontSize *= m_textScale;
  maybeSyncFontConfig();
  outSpans.clear();
  if (m_pangoContext == nullptr || text.empty() || byteOffsets.size() < 2) {
    return;
  }
  outSpans.reserve(byteOffsets.size() - 1);

  // Same layout as measureCursorStops, so spans and caret stops share one coordinate space.
  PangoLayout* layout = buildLayout(contentScale, text, fontSize, font, 0.0F, 0, TextAlign::Start);
  const float invScale = 1.0F / contentScale;
  const float pscale = 1.0F / static_cast<float>(PANGO_SCALE);
  for (std::size_t i = 0; i + 1 < byteOffsets.size(); ++i) {
    const std::size_t clampedOffset = std::min(byteOffsets[i], text.size());
    const int index = clampedOffset > static_cast<std::size_t>(std::numeric_limits<int>::max())
        ? std::numeric_limits<int>::max()
        : static_cast<int>(clampedOffset);
    PangoRectangle pos{};
    // Width is negative for a right-to-left character.
    pango_layout_index_to_pos(layout, index, &pos);
    const float x0 = static_cast<float>(pos.x) * pscale * invScale;
    const float x1 = static_cast<float>(pos.x + pos.width) * pscale * invScale;
    outSpans.push_back(TextCharSpan{std::min(x0, x1), std::max(x0, x1)});
  }

  g_object_unref(layout);
}

// ── Rasterization ───────────────────────────────────────────────────────────

void CairoTextRenderer::rasterizeLayout(
    float contentScale, const Shaped& shaped, const Color& color, bool tinted, float strokePx, const TextFont& font,
    CacheEntry& entry, bool atlas, int blurPx
) {
  PangoLayout* layout = shaped.blocks.front().layout;
  entry.ink = tinted ? CacheEntry::Ink::Coverage : CacheEntry::Ink::Rgba;
  // Pixel-sized surface: ceil the logical rect up.
  // For aligned multi-line text, Pango's logical rect is NOT anchored at x=0:
  // logical.x is the block's alignment offset within set_width (e.g. for
  // center-aligned text, logical.x = (set_width - widestLine) / 2). We use
  // logical.width as the surface width and subtract logical.x from each
  // per-line translation below so narrower lines stay centered relative to
  // the widest line within the tight surface.
  PangoRectangle inkLayout;
  PangoRectangle logicalLayout;
  extentsOf(shaped, &inkLayout, &logicalLayout);
  int pxWidth = (logicalLayout.width + PANGO_SCALE - 1) / PANGO_SCALE;
  int pxHeight = (logicalLayout.height + PANGO_SCALE - 1) / PANGO_SCALE;
  const int blockLeftPx = logicalLayout.x / PANGO_SCALE;

  // Expand surface when ink extends beyond logical bounds (e.g. Nerd Font icons).
  // A blurred raster also leaves room for the blur's reach on every side.
  const int blurPad = blurReach(blurPx);
  const int extraLeftPx = (std::max(0, logicalLayout.x - inkLayout.x) + PANGO_SCALE - 1) / PANGO_SCALE + blurPad;
  const int extraRightPx =
      (std::max(0, (inkLayout.x + inkLayout.width) - (logicalLayout.x + logicalLayout.width)) + PANGO_SCALE - 1)
          / PANGO_SCALE
      + blurPad;
  const int extraTopPx = (std::max(0, logicalLayout.y - inkLayout.y) + PANGO_SCALE - 1) / PANGO_SCALE + blurPad;
  const int extraBottomPx =
      (std::max(0, (inkLayout.y + inkLayout.height) - (logicalLayout.y + logicalLayout.height)) + PANGO_SCALE - 1)
          / PANGO_SCALE
      + blurPad;
  pxWidth += extraLeftPx + extraRightPx;
  pxHeight += extraTopPx + extraBottomPx;
  entry.inkOffsetX = static_cast<float>(extraLeftPx);

  // Guard against zero-sized surfaces Cairo rejects.
  pxWidth = std::max(1, pxWidth);
  pxHeight = std::max(1, pxHeight);

  // Baseline from top of layout, in raster pixels (shifted by any ink overhang
  // above). Integer division to match the row the line is actually drawn at
  // (the per-line translate below uses the same floored baseline), so draw()'s
  // quad placement and the rasterized ink agree even when Pango reports a
  // fractional baseline (hint metrics off).
  const int baselinePango = pango_layout_get_baseline(layout);
  entry.baselinePx = static_cast<float>(baselinePango / PANGO_SCALE + extraTopPx);
  // Marks are their own coverage texture, so both the glyph quads and the Cairo tiles take them the same way. Blurred
  // (shadow) text shows none, and sensitive text keeps no copy of its whitespace.
  const auto addMarks = [&] {
    if (font.showWhitespace != ShowWhitespace::None && blurPx == 0 && m_caching) {
      rasterizeMarks(shaped, font, pxWidth, pxHeight, extraLeftPx - blockLeftPx, extraTopPx, entry);
    }
  };
  if (atlas && buildAtlasQuads(tinted ? m_atlas : m_colorAtlas, shaped, extraLeftPx - blockLeftPx, extraTopPx, entry)) {
    entry.pixelWidth = pxWidth;
    entry.pixelHeight = pxHeight;
    entry.metrics = metricsFromLayout(contentScale, shaped);
    addMarks();
    return;
  }

  const int maxTex = textureLimit();

  // Width > the backend texture limit is rare (would need a single line wider
  // than the max). We clip rather than horizontally tile; horizontal tiling
  // would mean splitting glyphs across textures.
  if (pxWidth > maxTex) {
    kLog.warn("text width {}px exceeds backend texture limit {}; clipping", pxWidth, maxTex);
    pxWidth = maxTex;
  }

  entry.pixelWidth = pxWidth;
  entry.pixelHeight = pxHeight;
  entry.tiles.clear();
  entry.bytes = 0;

  // For very tall layouts we can't fit everything in one texture, so we split
  // the layout along line boundaries into tiles each ≤ maxTex tall. We walk
  // the layout's lines once via PangoLayoutIter, assign each line to a tile,
  // then rasterize each tile by drawing only its own lines (via
  // pango_cairo_show_layout_line at the line's local y). Drawing per-line
  // avoids any Pango/Cairo heuristic that might drop draws when the whole
  // layout is translated far off-surface.
  struct LineSlot {
    PangoLayoutLine* line = nullptr;
    int xLeftPx = 0;    // alignment offset of this line within the layout (pixels)
    int yTopPx = 0;     // top of line in full-layout raster pixels
    int baselinePx = 0; // baseline of line in full-layout raster pixels
  };
  struct TilePlan {
    int yTopPx = 0;
    int heightPx = 0;
    std::vector<LineSlot> lines;
  };

  std::vector<TilePlan> plan;
  {
    TilePlan current;
    current.yTopPx = 0;

    forEachLine(shaped, [&](PangoLayoutLine* line, const PangoRectangle& logical, int baseline) {
      const int lineTopPx = logical.y / PANGO_SCALE + extraTopPx;
      const int lineBottomPx = (logical.y + logical.height + PANGO_SCALE - 1) / PANGO_SCALE + extraTopPx;
      const int lineBaselinePx = baseline / PANGO_SCALE + extraTopPx;

      // If adding this line would push the current tile past maxTex, close
      // the current tile and start a new one at this line's top.
      if (!current.lines.empty() && (lineBottomPx - current.yTopPx) > maxTex) {
        plan.push_back(std::move(current));
        current = TilePlan{};
        current.yTopPx = lineTopPx;
      }

      LineSlot slot;
      slot.line = line;
      slot.xLeftPx = logical.x / PANGO_SCALE;
      slot.yTopPx = lineTopPx;
      slot.baselinePx = lineBaselinePx;
      current.lines.push_back(slot);
      return true;
    });

    if (!current.lines.empty()) {
      plan.push_back(std::move(current));
    }
  }

  // Each tile's heightPx reaches down to either the next tile's top or to
  // pxHeight (for the last tile), guaranteeing tiles abut on exact pixel
  // boundaries with no seams and that the last tile includes descenders.
  for (std::size_t i = 0; i < plan.size(); ++i) {
    const int nextTop = (i + 1 < plan.size()) ? plan[i + 1].yTopPx : pxHeight;
    plan[i].heightPx = std::max(1, nextTop - plan[i].yTopPx);
  }

  if (plan.empty()) {
    // Nothing to render (empty layout). Leave entry.tiles empty.
    entry.metrics = metricsFromLayout(contentScale, shaped);
    return;
  }

  // Rasterize each planned tile.
  // Tinted path: CAIRO_FORMAT_A8 coverage mask, 1 byte/pixel alpha upload,
  // color applied in shader (u_tint). Color-independent → one cache entry per
  // string serves every color animation state.
  // Untinted path: CAIRO_FORMAT_ARGB32 with `color` baked in, BGRA->RGBA
  // swizzle, RGBA upload. Used for COLR color emoji.
  const int bytesPerPixel = tinted ? 1 : 4;
  const int tightRowBytes = pxWidth * bytesPerPixel;
  std::vector<unsigned char> tight;
  // Caching is off only for sensitive text: its pixels show the text, so no copy may outlive the upload.
  const bool wipe = !m_caching;
  struct WipeOnExit {
    std::vector<unsigned char>& bytes;
    bool on;
    ~WipeOnExit() {
      if (on) {
        bytes.resize(bytes.capacity());
        util::secureWipe(bytes.data(), bytes.size());
      }
    }
  } wipeTight{tight, wipe};
  // A blurred raster blurs the whole layout once: per-tile blurs would cut the halo at tile seams and
  // normalise each tile to its own peak.
  const bool blurWhole = blurPx > 0;
  if (wipe) {
    int reserveH = pxHeight;
    if (!blurWhole) {
      reserveH = 0;
      for (const auto& tilePlan : plan) {
        reserveH = std::max(reserveH, tilePlan.heightPx);
      }
    }
    tight.reserve(static_cast<std::size_t>(tightRowBytes) * static_cast<std::size_t>(reserveH));
  }

  const auto rasterTile = [&](const TilePlan& tilePlan, unsigned char* out) {
    const int tileH = tilePlan.heightPx;
    const cairo_format_t fmt = tinted ? CAIRO_FORMAT_A8 : CAIRO_FORMAT_ARGB32;
    cairo_surface_t* surface = cairo_image_surface_create(fmt, pxWidth, tileH);
    cairo_t* cr = cairo_create(surface);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    if (tinted) {
      // A8: rgb ignored, opaque alpha so show_glyphs writes coverage = 1.
      cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 1.0);
    } else if (font.gradientFrom != 0 || font.gradientTo != 0) {
      const auto stop = [](cairo_pattern_t* pattern, double at, std::uint32_t rgba) {
        cairo_pattern_add_color_stop_rgba(
            pattern, at, ((rgba >> 24U) & 0xFFU) / 255.0, ((rgba >> 16U) & 0xFFU) / 255.0,
            ((rgba >> 8U) & 0xFFU) / 255.0, (rgba & 0xFFU) / 255.0
        );
      };
      cairo_pattern_t* gradient =
          cairo_pattern_create_linear(0.0, -tilePlan.yTopPx, pxWidth, pxHeight - tilePlan.yTopPx);
      stop(gradient, 0.0, font.gradientFrom);
      stop(gradient, 1.0, font.gradientTo);
      cairo_set_source(cr, gradient);
      cairo_pattern_destroy(gradient);
    } else {
      cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);
    }

    // Draw only this tile's lines. show_layout_line draws at the current
    // device origin placing the line's BASELINE at y=0, so move the device
    // origin to the line's baseline within the tile.
    for (const auto& ls : tilePlan.lines) {
      const auto baselineInTile = static_cast<double>(ls.baselinePx - tilePlan.yTopPx);
      cairo_save(cr);
      cairo_translate(cr, static_cast<double>(ls.xLeftPx - blockLeftPx + extraLeftPx), baselineInTile);
      if (strokePx > 0.0F) {
        // Variable fonts overlap contours: stroke twice as wide, then clear the fill, so only the outer edge stays.
        pango_cairo_layout_line_path(cr, ls.line);
        cairo_set_line_width(cr, strokePx * 2.0F);
        cairo_stroke_preserve(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
        cairo_fill(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
      } else {
        pango_cairo_show_layout_line(cr, ls.line);
      }
      cairo_restore(cr);
    }

    cairo_destroy(cr);
    cairo_surface_flush(surface);

    const int stride = cairo_image_surface_get_stride(surface);
    unsigned char* data = cairo_image_surface_get_data(surface);
    if (!tinted) {
      swizzleBgraToRgba(data, pxWidth, tileH, stride);
    }

    // Repack tightly because the backend upload path expects contiguous rows.
    for (int y = 0; y < tileH; ++y) {
      std::memcpy(out + y * tightRowBytes, data + y * stride, static_cast<std::size_t>(tightRowBytes));
    }
    if (wipe) {
      util::secureWipe(data, static_cast<std::size_t>(stride) * static_cast<std::size_t>(tileH));
    }
    cairo_surface_destroy(surface);
  };

  const auto uploadTile = [&](const TilePlan& tilePlan, const unsigned char* pixels) {
    const int tileH = tilePlan.heightPx;
    TextureHandle texture = m_textureManager->loadFromPixels(
        pixels, pxWidth, tileH, tinted ? TextureDataFormat::Alpha : TextureDataFormat::Rgba, TextureFilter::Linear
    );
    if (texture.id == 0) {
      for (auto& tile : entry.tiles) {
        m_textureManager->unload(tile.texture);
      }
      entry.tiles.clear();
      entry.bytes = 0;
      return false;
    }
    Tile tile;
    tile.texture = texture;
    tile.pixelHeight = tileH;
    tile.pixelYOffset = tilePlan.yTopPx;
    entry.tiles.push_back(tile);
    entry.bytes += static_cast<std::size_t>(tightRowBytes) * static_cast<std::size_t>(tileH);
    return true;
  };

  const auto rowsAt = [&](const TilePlan& tilePlan) {
    return tight.data() + static_cast<std::size_t>(tilePlan.yTopPx) * static_cast<std::size_t>(tightRowBytes);
  };
  if (blurWhole) {
    tight.assign(static_cast<std::size_t>(tightRowBytes) * static_cast<std::size_t>(pxHeight), 0);
    for (const auto& tilePlan : plan) {
      rasterTile(tilePlan, rowsAt(tilePlan));
    }
    blurAlpha(tight, pxWidth, pxHeight, blurPx, wipe);
  }
  for (const auto& tilePlan : plan) {
    if (!blurWhole) {
      tight.resize(static_cast<std::size_t>(tightRowBytes) * static_cast<std::size_t>(tilePlan.heightPx));
      rasterTile(tilePlan, tight.data());
    }
    if (m_textureManager == nullptr) {
      entry.tiles.clear();
      entry.bytes = 0;
      break;
    }
    if (!uploadTile(tilePlan, blurWhole ? rowsAt(tilePlan) : tight.data())) {
      break;
    }
  }

  entry.metrics = metricsFromLayout(contentScale, shaped);
  addMarks();
}

int CairoTextRenderer::textureLimit() {
  if (m_glMaxTextureSize <= 0 && m_backend != nullptr) {
    m_glMaxTextureSize = m_backend->maxTextureSize();
  }
  if (m_glMaxTextureSize <= 0) {
    m_glMaxTextureSize = 2048; // conservative fallback
  }
  return m_glMaxTextureSize;
}

void CairoTextRenderer::rasterizeMarks(
    const Shaped& shaped, const TextFont& font, int pxWidth, int pxHeight, int originX, int originY, CacheEntry& entry
) {
  if (m_textureManager == nullptr) {
    return;
  }
  std::vector<WhitespaceMark> marks;
  for (const auto& block : shaped.blocks) {
    collectWhitespaceMarks(block.layout, block.y, font.showWhitespace, marks);
  }
  if (marks.empty()) {
    return;
  }
  const double em = layoutEmPx(shaped.blocks.front().layout);
  const int maxTex = textureLimit();
  const int width = std::min(pxWidth, maxTex);
  const double reach = em; // a mark's ink stays within this of its baseline row
  std::vector<unsigned char> tight;
  for (int top = 0; top < pxHeight; top += maxTex) {
    const int height = std::min(maxTex, pxHeight - top);
    const bool any = std::ranges::any_of(marks, [&](const WhitespaceMark& mark) {
      const double y = static_cast<double>(mark.baseline) + originY;
      return y + reach >= top && y - reach <= top + height;
    });
    if (!any) {
      continue;
    }
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_A8, width, height);
    cairo_t* cr = cairo_create(surface);
    cairo_translate(cr, originX, originY - top);
    paintWhitespaceMarks(cr, marks, em);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    const unsigned char* data = cairo_image_surface_get_data(surface);
    tight.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y) {
      std::memcpy(
          tight.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width),
          data + static_cast<std::ptrdiff_t>(y) * stride, static_cast<std::size_t>(width)
      );
    }
    cairo_surface_destroy(surface);
    TextureHandle texture =
        m_textureManager->loadFromPixels(tight.data(), width, height, TextureDataFormat::Alpha, TextureFilter::Linear);
    if (texture.id == 0) {
      for (auto& tile : entry.markTiles) {
        m_textureManager->unload(tile.texture);
        entry.bytes -= static_cast<std::size_t>(width) * static_cast<std::size_t>(tile.pixelHeight);
      }
      entry.markTiles.clear();
      return;
    }
    Tile tile;
    tile.texture = texture;
    tile.pixelHeight = height;
    tile.pixelYOffset = top;
    entry.markTiles.push_back(tile);
    entry.bytes += static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  }
  entry.markWidth = width;
}

TextAlphaRaster CairoTextRenderer::rasterizeWhitespaceMarks(
    float contentScale, std::string_view text, float fontSize, const TextFont& font
) {
  fontSize *= m_textScale;
  TextAlphaRaster out;
  if (text.empty() || fontSize <= 0.0F || contentScale <= 0.0F || font.showWhitespace == ShowWhitespace::None) {
    return out;
  }
  maybeSyncFontConfig();
  PangoLayout* layout =
      buildLayout(contentScale, text, fontSize, font, 0.0F, 1, TextAlign::Start, TextEllipsize::End, false);
  std::vector<WhitespaceMark> marks;
  collectWhitespaceMarks(layout, 0, font.showWhitespace, marks);
  PangoRectangle logical;
  pango_layout_get_pixel_extents(layout, nullptr, &logical);
  const double em = layoutEmPx(layout);
  const int baselinePx = pango_layout_get_baseline(layout) / PANGO_SCALE;
  g_object_unref(layout);
  if (marks.empty()) {
    return out;
  }
  out.width = std::max(1, logical.width);
  out.height = std::max(1, logical.height);
  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_A8, out.width, out.height);
  cairo_t* cr = cairo_create(surface);
  cairo_translate(cr, -logical.x, -logical.y);
  paintWhitespaceMarks(cr, marks, em);
  cairo_destroy(cr);
  cairo_surface_flush(surface);
  const int stride = cairo_image_surface_get_stride(surface);
  const unsigned char* data = cairo_image_surface_get_data(surface);
  out.alpha.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height));
  for (int y = 0; y < out.height; ++y) {
    std::memcpy(
        out.alpha.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(out.width),
        data + static_cast<std::ptrdiff_t>(y) * stride, static_cast<std::size_t>(out.width)
    );
  }
  cairo_surface_destroy(surface);
  out.scale = contentScale;
  out.left = static_cast<float>(logical.x) / contentScale;
  out.top = static_cast<float>(logical.y - baselinePx) / contentScale;
  return out;
}

// ── Cache management ────────────────────────────────────────────────────────


bool CairoTextRenderer::buildAtlasQuads(
    TextGlyphAtlas& atlas, const Shaped& shaped, int originXPx, int extraTopPx, CacheEntry& entry
) {
  // Queued runs read the atlas page, which the walk below can add to or reset.
  m_backend->flushBatches();
  const auto page = static_cast<float>(atlas.size());
  // A full page clears the atlas mid-walk and voids the quads made before it, so walk again once on the new page.
  for (int attempt = 0; attempt < 2; ++attempt) {
    const std::uint64_t generation = atlas.generation();
    entry.quadPositions.clear();
    entry.quadTexcoords.clear();
    bool ok = true;
    forEachLine(shaped, [&](PangoLayoutLine* line, const PangoRectangle& logical, int lineBaseline) {
      // Same integer line origin as the raster path's cairo_translate.
      const int lineX = logical.x / PANGO_SCALE + originXPx;
      const int baseline = lineBaseline / PANGO_SCALE + extraTopPx;
      int pen = 0;
      for (GSList* l = line->runs; l != nullptr && ok; l = l->next) {
        const auto* run = static_cast<const PangoGlyphItem*>(l->data);
        PangoFont* font = run->item->analysis.font;
        cairo_scaled_font_t* scaled =
            PANGO_IS_CAIRO_FONT(font) ? pango_cairo_font_get_scaled_font(PANGO_CAIRO_FONT(font)) : nullptr;
        if (scaled == nullptr) {
          ok = false;
          break;
        }
        for (int i = 0; i < run->glyphs->num_glyphs; ++i) {
          const PangoGlyphInfo& info = run->glyphs->glyphs[i];
          const int penAt = pen;
          pen += info.geometry.width;
          if (info.glyph == PANGO_GLYPH_EMPTY) {
            continue;
          }
          if ((info.glyph & PANGO_GLYPH_UNKNOWN_FLAG) != 0U) {
            ok = false;
            break;
          }
          // Cairo's image backend puts a glyph at floor(x + 1/8) with phase floor(4x + 1/2) & 3.
          const long quarter = std::lround(
              static_cast<double>(penAt + info.geometry.x_offset) * TextGlyphAtlas::kSubpixelSteps / PANGO_SCALE
          );
          const auto whole =
              static_cast<long>(std::floor(static_cast<double>(quarter) / TextGlyphAtlas::kSubpixelSteps));
          const auto phase = static_cast<int>(quarter - whole * TextGlyphAtlas::kSubpixelSteps);
          const TextGlyphAtlas::Glyph* glyph = atlas.glyph(*m_textureManager, scaled, info.glyph, phase);
          if (glyph == nullptr) {
            continue;
          }
          const auto x0 = static_cast<float>(lineX + whole + glyph->left);
          const auto y0 = static_cast<float>(
              baseline + std::lround(static_cast<double>(info.geometry.y_offset) / PANGO_SCALE) + glyph->top
          );
          const float x1 = x0 + glyph->width;
          const float y1 = y0 + glyph->height;
          const float u0 = glyph->x / page;
          const float v0 = glyph->y / page;
          const float u1 = (glyph->x + glyph->width) / page;
          const float v1 = (glyph->y + glyph->height) / page;
          entry.quadPositions.insert(entry.quadPositions.end(), {x0, y0, x1, y0, x0, y1, x0, y1, x1, y0, x1, y1});
          entry.quadTexcoords.insert(entry.quadTexcoords.end(), {u0, v0, u1, v0, u0, v1, u0, v1, u1, v0, u1, v1});
        }
      }
      return ok;
    });
    if (!ok || atlas.texture() == 0) {
      return false;
    }
    if (atlas.generation() == generation) {
      entry.ink = &atlas == &m_colorAtlas ? CacheEntry::Ink::ColorAtlas : CacheEntry::Ink::Atlas;
      entry.atlasGeneration = generation;
      entry.bytes = (entry.quadPositions.size() + entry.quadTexcoords.size()) * sizeof(float);
      return true;
    }
  }
  return false;
}

void CairoTextRenderer::releaseEntry(CacheKey& key, CacheEntry& entry, bool unload) noexcept {
  if (unload && m_textureManager != nullptr) {
    for (auto* tiles : {&entry.tiles, &entry.markTiles}) {
      for (auto& tile : *tiles) {
        m_textureManager->unload(tile.texture);
      }
    }
  }
  util::secureWipe(key.text);
}

TextAlphaRaster
CairoTextRenderer::rasterizeAlpha(float contentScale, std::string_view text, float fontSize, const TextFont& font) {
  fontSize *= m_textScale;
  TextAlphaRaster out;
  if (text.empty() || fontSize <= 0.0F || contentScale <= 0.0F) {
    return out;
  }
  maybeSyncFontConfig();
  PangoLayout* layout =
      buildLayout(contentScale, text, fontSize, font, 0.0F, 1, TextAlign::Start, TextEllipsize::End, false);
  PangoRectangle ink;
  PangoRectangle logical;
  pango_layout_get_pixel_extents(layout, &ink, &logical);
  const double strokePx = static_cast<double>(font.stroke * fontSize * contentScale);
  const int pad = 1 + static_cast<int>(std::ceil(strokePx));
  const int x0 = ink.x - pad;
  const int y0 = ink.y - pad;
  out.width = std::max(1, ink.width + pad * 2);
  out.height = std::max(1, ink.height + pad * 2);
  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_A8, out.width, out.height);
  cairo_t* cr = cairo_create(surface);
  cairo_translate(cr, -x0, -y0);
  cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 1.0);
  if (strokePx > 0.0) {
    pango_cairo_layout_path(cr, layout);
    cairo_set_line_width(cr, strokePx);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);
  } else {
    pango_cairo_show_layout(cr, layout);
  }
  cairo_destroy(cr);
  cairo_surface_flush(surface);
  const int stride = cairo_image_surface_get_stride(surface);
  const unsigned char* data = cairo_image_surface_get_data(surface);
  out.alpha.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height));
  for (int y = 0; y < out.height; ++y) {
    std::memcpy(out.alpha.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(out.width),
                data + static_cast<std::ptrdiff_t>(y) * stride, static_cast<std::size_t>(out.width));
  }
  cairo_surface_destroy(surface);
  const int baselinePx = pango_layout_get_baseline(layout) / PANGO_SCALE;
  g_object_unref(layout);
  out.scale = contentScale;
  out.left = static_cast<float>(x0) / contentScale;
  out.top = static_cast<float>(y0 - baselinePx) / contentScale;
  return out;
}

CairoTextRenderer::CacheEntry* CairoTextRenderer::lookupOrRasterize(
    float contentScale, std::string_view text, float fontSize, const TextFont& font, float maxWidth, int maxLines,
    TextAlign align, const Color& color, TextEllipsize ellipsize, bool useMarkup, float blur
) {
  // A blurred entry is the text's coverage only (colour glyphs too): a shadow takes one tint.
  const int blurPx = blur > 0.0F ? std::max(1, static_cast<int>(std::lround(blur * contentScale))) : 0;
  // Tinted (A8 coverage) entries are color-independent — the shader applies
  // u_tint at draw time, so one cache entry serves every color. RGBA entries
  // (mixed content with COLR emoji) bake non-emoji ink color into the Cairo
  // surface, so rgb must be part of the key. Alpha is normalized to 1.0 in
  // the key AND in the rasterized source so opacity animations on mixed
  // strings still reuse one entry.
  if (!m_caching) {
    const Shaped shaped =
        shape(contentScale, text, fontSize, font, maxWidth * contentScale, maxLines, align, ellipsize, useMarkup);
    const bool tinted =
        blurPx > 0 || (font.gradientFrom == 0 && font.gradientTo == 0 && layoutInk(shaped) == LayoutInk::Plain);
    Color rasterColor = color;
    if (!tinted) {
      rasterColor.a = 1.0F;
    }
    CacheEntry& entry = m_transient.emplace_back();
    rasterizeLayout(
        contentScale, shaped, rasterColor, tinted, font.stroke * fontSize * contentScale, font, entry, false, blurPx
    );
    return &entry;
  }
  CacheKey key;
  key.text.assign(text);
  key.font = font;
  key.sizeBits = sizeKey(fontSize);
  key.maxWidthBits = sizeKey(std::max(0.0F, maxWidth));
  key.scaleBits = scaleKey(contentScale);
  key.maxLines = static_cast<std::uint16_t>(std::max(0, maxLines));
  key.align = align;
  key.ellipsize = ellipsize;
  key.useMarkup = useMarkup;
  key.blurBits = static_cast<std::uint32_t>(blurPx);
  if (CacheEntry* hit = m_cache.find(key)) {
    if ((hit->ink != CacheEntry::Ink::Atlas && hit->ink != CacheEntry::Ink::ColorAtlas)
        || hit->atlasGeneration == atlasOf(*hit).generation()) {
      return hit;
    }
    m_cache.erase(key);
  }

  key.colorRgba = packColorRgb(color);
  if (CacheEntry* hit = m_cache.find(key)) {
    return hit;
  }

  MetricsKey mkey;
  mkey.text = key.text;
  mkey.font = key.font;
  mkey.sizeBits = key.sizeBits;
  mkey.maxWidthBits = key.maxWidthBits;
  mkey.scaleBits = key.scaleBits;
  mkey.maxLines = key.maxLines;
  mkey.align = key.align;
  mkey.ellipsize = key.ellipsize;
  mkey.useMarkup = key.useMarkup;
  Shaped shaped = takeShaped(mkey);
  if (shaped.blocks.empty()) {
    shaped = shape(contentScale, text, fontSize, font, maxWidth * contentScale, maxLines, align, ellipsize, useMarkup);
  }
  const LayoutInk ink = blurPx > 0                                          ? LayoutInk::Plain
                        : font.gradientFrom == 0 && font.gradientTo == 0 ? layoutInk(shaped)
                                                                         : LayoutInk::Mixed;
  const bool tinted = ink == LayoutInk::Plain;
  // Colour glyphs ignore the ink colour, so one entry serves every colour.
  if (ink != LayoutInk::Mixed) {
    key.colorRgba = 0U;
  }
  Color rasterColor = color;
  if (!tinted) {
    rasterColor.a = 1.0F;
  }
  CacheEntry entry{};
  // Large text gains little from the atlas, and its glyphs would crowd the page.
  const bool atlas = ink != LayoutInk::Mixed && blurPx == 0 && font.stroke == 0.0F && !useMarkup
                     && m_textureManager != nullptr && fontSize * contentScale <= kAtlasMaxPx;
  rasterizeLayout(
      contentScale, shaped, rasterColor, tinted, font.stroke * fontSize * contentScale, font, entry, atlas, blurPx
  );

  if (m_metricsCache.size() >= kMaxMetricsEntries) {
    wipeAndClear(m_metricsCache);
  }
  m_metricsCache.emplace(std::move(mkey), entry.metrics);

  return &m_cache.put(std::move(key), std::move(entry));
}

void CairoTextRenderer::evictUnusedBefore(std::chrono::steady_clock::time_point cutoff) { m_cache.evictUnusedBefore(cutoff); }

// ── draw ────────────────────────────────────────────────────────────────────

void CairoTextRenderer::draw(
    float contentScale, float surfaceWidth, float surfaceHeight, float x, float baselineY, std::string_view text,
    float fontSize, const Color& color, const Mat3& transform, const TextFont& font, float maxWidth, int maxLines,
    TextAlign align, TextEllipsize ellipsize, bool useMarkup, float blur
) {
  fontSize *= m_textScale;
  maybeSyncFontConfig();
  if (m_pangoContext == nullptr || m_backend == nullptr || text.empty()) {
    return;
  }

  CacheEntry* entry =
      lookupOrRasterize(contentScale, text, fontSize, font, maxWidth, maxLines, align, color, ellipsize, useMarkup, blur);
  const bool atlasInk = entry != nullptr && (entry->ink == CacheEntry::Ink::Atlas || entry->ink == CacheEntry::Ink::ColorAtlas);
  if (entry == nullptr || (entry->tiles.empty() && !atlasInk)) {
    return;
  }
  if (entry->tiles.size() > 1) {
    kLog.warn(
        "draw tiles={} pxW={} pxH={} baseXY=({}, {})", entry->tiles.size(), entry->pixelWidth, entry->pixelHeight, x,
        baselineY
    );
  }

  const float invScale = 1.0F / contentScale;
  const float quadW = static_cast<float>(entry->pixelWidth) * invScale;
  const float baselineLocal = entry->baselinePx * invScale;

  // Translate the quad so that `baselineY` (local) lines up with the raster
  // surface's baseline row. With baselineY=0 (callers using Label), the surface
  // is shifted up by `baselineLocal`, placing the baseline at local y=0.
  // Shift left by inkOffsetX so the logical text origin stays at `x`.
  const float inkOffX = entry->inkOffsetX * invScale;
  const Mat3 localTranslation = Mat3::translation(x - inkOffX, baselineY - baselineLocal);
  Mat3 baseWorld = transform * localTranslation;

  // Snap the glyph quad's origin to the nearest buffer pixel. Without this,
  // fractional layout positions place the quad at sub-pixel offsets and
  // linear filtering samples across texel boundaries -> noticeable blur even at 1x.
  // Snap in buffer-pixel space so HiDPI outputs still benefit.
  //
  // Only snap when the transform is axis-aligned (no rotation/skew). During
  // a rotation animation, snapping causes the translation to jump by whole
  // buffer pixels between frames, which looks jittery.
  if (isAxisAligned(baseWorld)) {
    baseWorld.m[6] = snapToBufferPixel(baseWorld.m[6], contentScale);
    baseWorld.m[7] = snapToBufferPixel(baseWorld.m[7], contentScale);
  }

  const auto drawMarks = [&] {
    if (entry->markTiles.empty()) {
      return;
    }
    Color ink = color;
    if (font.whitespaceInk != 0) {
      ink = rgbaHex(font.whitespaceInk);
      ink.a *= color.a;
    } else {
      ink.a = color.a * 0.4F;
    }
    const float markW = static_cast<float>(entry->markWidth) * invScale;
    for (const auto& tile : entry->markTiles) {
      m_backend->drawGlyph(
          RenderGlyphDraw{
              .texture = tile.texture.id,
              .surfaceWidth = surfaceWidth,
              .surfaceHeight = surfaceHeight,
              .width = markW,
              .height = static_cast<float>(tile.pixelHeight) * invScale,
              .opacity = 1.0F,
              .tint = ink,
              .tinted = true,
              .transform = baseWorld * Mat3::translation(0.0F, static_cast<float>(tile.pixelYOffset) * invScale),
          }
      );
    }
  };

  if (atlasInk) {
    m_runPositions.resize(entry->quadPositions.size());
    for (std::size_t i = 0; i + 1 < m_runPositions.size(); i += 2) {
      const Vec2 p =
          baseWorld.transformPoint(entry->quadPositions[i] * invScale, entry->quadPositions[i + 1] * invScale);
      m_runPositions[i] = p.x;
      m_runPositions[i + 1] = p.y;
    }
    m_backend->drawGlyphRun(
        RenderGlyphRun{
            .texture = atlasOf(*entry).texture(),
            .surfaceWidth = surfaceWidth,
            .surfaceHeight = surfaceHeight,
            .positions = m_runPositions,
            .texcoords = entry->quadTexcoords,
            .opacity = entry->ink == CacheEntry::Ink::ColorAtlas ? color.a : 1.0F,
            .tint = entry->ink == CacheEntry::Ink::ColorAtlas ? rgba(1.0F, 1.0F, 1.0F, 1.0F) : color,
            .color = entry->ink == CacheEntry::Ink::ColorAtlas,
        }
    );
    drawMarks();
    return;
  }

  // Emit one quad per tile. Tiles share the same X/width and abut on exact
  // buffer-pixel boundaries (pixelYOffset is an integer number of raster
  // pixels), so there is no seam between adjacent tiles even at fractional
  // content scales.
  for (const auto& tile : entry->tiles) {
    const float tileYLocal = static_cast<float>(tile.pixelYOffset) * invScale;
    const float tileH = static_cast<float>(tile.pixelHeight) * invScale;
    const Mat3 tileWorld = baseWorld * Mat3::translation(0.0F, tileYLocal);
    if (entry->ink == CacheEntry::Ink::Coverage) {
      m_backend->drawGlyph(
          RenderGlyphDraw{
              .texture = tile.texture.id,
              .surfaceWidth = surfaceWidth,
              .surfaceHeight = surfaceHeight,
              .width = quadW,
              .height = tileH,
              .opacity = 1.0F,
              .tint = color,
              .tinted = true,
              .transform = tileWorld,
          }
      );
    } else {
      // RGBA entries are rasterized at alpha=1.0 and color-keyed by rgb, so
      // the caller's alpha is applied here as opacity.
      m_backend->drawGlyph(
          RenderGlyphDraw{
              .texture = tile.texture.id,
              .surfaceWidth = surfaceWidth,
              .surfaceHeight = surfaceHeight,
              .width = quadW,
              .height = tileH,
              .opacity = color.a,
              .transform = tileWorld,
          }
      );
    }
  }
  drawMarks();
}
