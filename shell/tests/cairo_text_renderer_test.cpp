#include "render/text/cairo_text_renderer.h"
#include "render/text/pango_caret.h"
#include "tests/test_main.h"

#include <pango/pangocairo.h>

#include <array>
#include <cmath>
#include <print>
#include <string>
#include <string_view>
#include <vector>

namespace {

  bool sameMetrics(const CairoTextRenderer::TextMetrics& lhs, const CairoTextRenderer::TextMetrics& rhs) {
    constexpr float epsilon = 0.0001F;
    return std::abs(lhs.width - rhs.width) < epsilon
        && std::abs(lhs.top - rhs.top) < epsilon
        && std::abs(lhs.bottom - rhs.bottom) < epsilon
        && lhs.lineCount == rhs.lineCount;
  }

  // Wrapping-boundary cache correctness: a cached measurement at one width must
  // not reuse metrics computed for a different width.
  int wrappingBoundaryCase(CairoTextRenderer& renderer) {
    constexpr std::string_view text =
        "Error: Error while parsing table header: expected a comment or whitespace, saw 't'";
    constexpr float fontSize = 14.0F;
    const float naturalWidth = renderer.measure(1.0F, text, fontSize).width;
    constexpr std::array deltas{0.0005F, 0.001F, 0.002F, 0.003F, 0.004F, 0.006F};

    for (const float delta : deltas) {
      renderer.notifyFontConfigChanged();
      const auto above = renderer.measure(1.0F, text, fontSize, {FontWeight::Normal}, naturalWidth + delta, 3);
      renderer.notifyFontConfigChanged();
      const auto expectedBelow = renderer.measure(1.0F, text, fontSize, {FontWeight::Normal}, naturalWidth - delta, 3);
      if (above.lineCount == expectedBelow.lineCount) {
        continue;
      }

      renderer.notifyFontConfigChanged();
      [[maybe_unused]] const auto cachedAbove =
          renderer.measure(1.0F, text, fontSize, {FontWeight::Normal}, naturalWidth + delta, 3);
      const auto cachedBelow = renderer.measure(1.0F, text, fontSize, {FontWeight::Normal}, naturalWidth - delta, 3);
      if (cachedBelow.lineCount != expectedBelow.lineCount) {
        std::println(
            stderr,
            "cairo_text_renderer_test: FAIL: cached measurement at width {} reused metrics from width {} "
            "(expected {} lines, got {})",
            naturalWidth - delta, naturalWidth + delta, expectedBelow.lineCount, cachedBelow.lineCount
        );
        return 1;
      }
      return 0;
    }

    std::println(stderr, "cairo_text_renderer_test: FAIL: could not establish a wrapping boundary");
    return 1;
  }

  // The metrics cache is keyed by content scale: interleaving 1.0x and 1.25x
  // measurements of the same text must return per-scale-repeatable results, and
  // an intervening call at the other scale must not corrupt the cached result.
  int scaleKeyedCacheCase(CairoTextRenderer& renderer) {
    constexpr std::string_view text = "The quick brown fox";
    constexpr float fontSize = 16.0F;

    const auto oneA = renderer.measure(1.0F, text, fontSize);
    const auto hiA = renderer.measure(1.25F, text, fontSize);
    const auto oneB = renderer.measure(1.0F, text, fontSize); // cache hit at 1.0x
    const auto hiB = renderer.measure(1.25F, text, fontSize); // cache hit at 1.25x

    if (!sameMetrics(oneA, oneB)) {
      std::println(
          stderr,
          "cairo_text_renderer_test: FAIL: 1.0x measurement not repeatable across a 1.25x call "
          "(width {} vs {}, lines {} vs {})",
          oneA.width, oneB.width, oneA.lineCount, oneB.lineCount
      );
      return 1;
    }
    if (!sameMetrics(hiA, hiB)) {
      std::println(
          stderr,
          "cairo_text_renderer_test: FAIL: 1.25x measurement not repeatable across a 1.0x call "
          "(width {} vs {}, lines {} vs {})",
          hiA.width, hiB.width, hiA.lineCount, hiB.lineCount
      );
      return 1;
    }
    return 0;
  }

} // namespace

namespace {
  // Positive tracking widens the run, negative narrows it, and an unchanged run keeps its width.
  int trackingCase(CairoTextRenderer& renderer) {
    constexpr std::string_view text = "Tracking width";
    TextFont plain{FontWeight::Normal};
    TextFont wide = plain;
    wide.tracking = 0.05F;
    TextFont tight = plain;
    tight.tracking = -0.05F;
    const float w0 = renderer.measure(1.0F, text, 13.0F, plain).width;
    const float w1 = renderer.measure(1.0F, text, 13.0F, wide).width;
    const float w2 = renderer.measure(1.0F, text, 13.0F, tight).width;
    // 14 glyphs, 13 gaps: spacing after the last glyph would widen the run by a 14th unit.
    const float unit = 0.05F * 13.0F;
    if (std::abs((w1 - w0) - 13.0F * unit) >= 0.25F || std::abs((w0 - w2) - 13.0F * unit) >= 0.25F) {
      std::println(stderr, "cairo_text_renderer_test: FAIL: tracking widths {} {} {}", w2, w0, w1);
      return 1;
    }
    // A box as wide as the text was measured to be holds all of it, as a label in a button does.
    for (float size = 9.0F; size < 16.0F; size += 0.25F) {
      const float natural = renderer.measure(1.0F, text, size, wide).width;
      if (renderer.measure(1.0F, text, size, wide, std::ceil(natural), 1).ellipsized) {
        std::println(stderr, "cairo_text_renderer_test: FAIL: tracked text of width {} is cut at size {}", natural, size);
        return 1;
      }
    }
    return 0;
  }
  // A revealed password is measured with caching off: no cache may keep it.
  int sensitiveCase(CairoTextRenderer& renderer) {
    (void)renderer.measure(1.0F, "ordinary label", 13.0F);
    if (!renderer.holdsText("ordinary label")) {
      std::println(stderr, "cairo_text_renderer_test: FAIL: holdsText misses a cached text");
      return 1;
    }
    renderer.setCaching(false);
    (void)renderer.measure(1.0F, "hunter2-secret", 13.0F);
    renderer.setCaching(true);
    if (renderer.holdsText("hunter2-secret")) {
      std::println(stderr, "cairo_text_renderer_test: FAIL: the metrics cache kept sensitive text");
      return 1;
    }
    // A value drawn unmasked, then masked again: the next frame drops it.
    (void)renderer.measure(1.0F, "shown-then-masked", 13.0F);
    CairoTextRenderer::forgetAllText();
    renderer.releaseTransient();
    if (renderer.holdsText("shown-then-masked")) {
      std::println(stderr, "cairo_text_renderer_test: FAIL: forgetAllText left a cached text");
      return 1;
    }
    return 0;
  }

  // The one-walk caret pass gives Pango's own strong caret at every character boundary.
  int caretWalkCase() {
    struct Sample {
      const char* text;
      bool markup;
    };
    constexpr std::array samples{
        Sample{"plain ascii words that wrap across several rows of the layout", false},
        Sample{"mixed \u05e9\u05dc\u05d5\u05dd 123 \u0645\u0631\u062d\u0628\u0627 text and \u05e2\u05d5\u05d3 more", false},
        Sample{"\u05e9\u05dc\u05d5\u05dd world \u05e2\u05d5\u05dc\u05dd 42 \u05e1\u05d5\u05e3", false},
        Sample{"line one\r\n\r\n\tindented\r\nlast", false},
        Sample{"para\u2029next\rold mac\n\n", false},
        Sample{"e\u0301 combining, \U0001F469\u200D\U0001F4BB zwj, fi ligature", false},
        Sample{"<b>bold</b> and <span size=\"x-large\">big text</span> then <i>italic words</i>", true},
        Sample{"", false},
    };
    PangoContext* context = pango_font_map_create_context(pango_cairo_font_map_get_default());
    int failures = 0;
    for (const Sample& sample : samples) {
      for (const int width : {-1, 90, 160}) {
        PangoLayout* layout = pango_layout_new(context);
        if (sample.markup) {
          pango_layout_set_markup(layout, sample.text, -1);
        } else {
          pango_layout_set_text(layout, sample.text, -1);
        }
        pango_layout_set_width(layout, width < 0 ? -1 : width * PANGO_SCALE);
        pango_layout_set_indent(layout, width == 160 ? -20 * PANGO_SCALE : 0);
        const std::string_view text = pango_layout_get_text(layout);
        std::vector<int> indices;
        for (const char* p = text.data(); p <= text.data() + text.size(); p = g_utf8_next_char(p)) {
          indices.push_back(static_cast<int>(p - text.data()));
          if (p == text.data() + text.size()) {
            break;
          }
        }
        std::vector<PangoRectangle> walked(indices.size());
        pangoStrongCarets(layout, indices, walked);
        for (std::size_t i = 0; i < indices.size(); ++i) {
          PangoRectangle strong;
          pango_layout_get_cursor_pos(layout, indices[i], &strong, nullptr);
          if (strong.x != walked[i].x || strong.y != walked[i].y || strong.height != walked[i].height) {
            std::println(
                stderr, "cairo_text_renderer_test: FAIL: caret walk at byte {} of \"{}\" (width {}): {},{},{} vs {},{},{}",
                indices[i], sample.text, width, walked[i].x, walked[i].y, walked[i].height, strong.x, strong.y,
                strong.height
            );
            ++failures;
            break;
          }
        }
        g_object_unref(layout);
      }
    }
    g_object_unref(context);
    return failures == 0 ? 0 : 1;
  }

  std::vector<TextCursorStop> stopsOf(
      CairoTextRenderer& renderer, std::string_view text, float width, const TextFont& font
  ) {
    std::vector<std::size_t> offsets(text.size() + 1);
    for (std::size_t i = 0; i < offsets.size(); ++i) {
      offsets[i] = i;
    }
    std::vector<TextCursorStop> stops;
    renderer.measureCursorStopsWrapped(1.0F, text, 13.0F, offsets, width, stops, font);
    return stops;
  }

  // The first byte of the second row of the paragraph that starts at `from`.
  std::size_t secondRow(const std::vector<TextCursorStop>& stops, std::size_t from) {
    for (std::size_t i = from + 1; i < stops.size(); ++i) {
      if (stops[i].y > stops[from].y + 0.5F) {
        return i;
      }
    }
    return 0;
  }

  // Code views: a wrapped paragraph's next rows start under its first non-blank character.
  int hangWrapsCase(CairoTextRenderer& renderer) {
    TextFont flat{FontWeight::Normal};
    flat.family = "monospace";
    TextFont hang = flat;
    hang.hangWraps = true;
    constexpr float width = 220.0F;

    constexpr std::string_view one = "    int total = alpha + beta + gamma + delta + epsilon + zeta + eta;";
    const auto flatStops = stopsOf(renderer, one, width, flat);
    const auto hangStops = stopsOf(renderer, one, width, hang);
    const std::size_t flatRow = secondRow(flatStops, 0);
    const std::size_t hangRow = secondRow(hangStops, 0);
    if (flatRow == 0 || hangRow == 0 || flatStops[flatRow].x > 0.5F
        || std::abs(hangStops[hangRow].x - hangStops[4].x) > 0.5F) {
      std::println(stderr, "cairo_text_renderer_test: FAIL: one wrapped paragraph does not hang under its indent");
      return 1;
    }

    // Paragraphs with different indents shape as separate blocks stacked in order.
    constexpr std::string_view many = "  short\n  alpha beta gamma delta epsilon zeta eta theta\n\n"
                                      "\tiota kappa lambda mu nu xi omicron pi rho sigma\r\nend";
    const auto stops = stopsOf(renderer, many, width, hang);
    const std::size_t second = many.find("  alpha");
    const std::size_t third = many.find("\tiota");
    const std::size_t end = many.find("end");
    const std::size_t row2 = secondRow(stops, second);
    const std::size_t row3 = secondRow(stops, third);
    bool ordered = true;
    for (std::size_t i = 1; i < stops.size(); ++i) {
      ordered = ordered && stops[i].y + 0.5F >= stops[i - 1].y;
    }
    if (row2 == 0 || row3 == 0 || !ordered || std::abs(stops[row2].x - stops[second + 2].x) > 0.5F
        || std::abs(stops[row3].x - stops[third + 1].x) > 0.5F || stops[end].x > 0.5F
        || stops[end].y <= stops[row3].y) {
      std::println(stderr, "cairo_text_renderer_test: FAIL: paragraphs with different indents lost their hang or order");
      return 1;
    }
    const auto metrics = renderer.measure(1.0F, many, 13.0F, hang, width);
    if (std::abs(metrics.bottom - metrics.top - (stops[end].y + stops[end].height - stops[0].y)) > 1.0F) {
      std::println(stderr, "cairo_text_renderer_test: FAIL: split text height {} does not reach its last row", metrics.bottom - metrics.top);
      return 1;
    }

    // Text that fits keeps the same rows with or without hanging.
    constexpr std::string_view fits = "    short line\n\tanother";
    const auto a = stopsOf(renderer, fits, width, flat);
    const auto b = stopsOf(renderer, fits, width, hang);
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (a[i].x != b[i].x || a[i].y != b[i].y || a[i].height != b[i].height) {
        std::println(stderr, "cairo_text_renderer_test: FAIL: hanging moved a caret in text that fits, byte {}", i);
        return 1;
      }
    }

    // Markup spans land on their own text after the split.
    const std::string body = "  aa bb cc dd ee ff gg hh ii jj kk ll\n\tmm nn oo pp qq rr ss tt uu vv ww\n    ";
    const auto small = renderer.measure(1.0F, body + "xx yy", 13.0F, hang, width, 0, TextAlign::Start,
                                        TextEllipsize::End, true);
    const auto large = renderer.measure(1.0F, body + "<span size=\"xx-large\">xx</span> yy", 13.0F, hang, width,
                                        0, TextAlign::Start, TextEllipsize::End, true);
    if (large.bottom - large.top <= small.bottom - small.top + 4.0F) {
      std::println(stderr, "cairo_text_renderer_test: FAIL: a markup span in a later block was lost");
      return 1;
    }
    return 0;
  }

  // Hanging text is kept by paragraph; text that may not be kept is laid out whole. Both put every caret in one place.
  int hangKeptCase(CairoTextRenderer& renderer) {
    constexpr std::string_view texts[] = {
        "one\n  two words that wrap at this width for sure\n\n\tthree words that wrap at this width too\r\nend\n",
        "\n\n    \n  deep text that is longer than the row it starts in\nplain text that is longer than one row\n  ",
        "  שלום עולם שלום עולם שלום עולם\n123\n  latin after it that wraps at this width as well\n",
    };
    TextFont font{FontWeight::Normal};
    font.hangWraps = true;
    for (const float spacing : {0.0F, 1.5F}) {
      font.lineSpacing = spacing;
      for (const std::string_view text : texts) {
        // With two fonts each kept paragraph is spaced by its own rows, the whole text by those of its first font.
        if (spacing > 0.0F && text == texts[2]) {
          continue;
        }
        const auto kept = stopsOf(renderer, text, 180.0F, font);
        renderer.setCaching(false);
        const auto whole = stopsOf(renderer, text, 180.0F, font);
        renderer.setCaching(true);
        for (std::size_t i = 0; i < whole.size(); ++i) {
          if (kept.size() != whole.size() || std::abs(kept[i].x - whole[i].x) > 0.01F
              || std::abs(kept[i].y - whole[i].y) > 0.01F || std::abs(kept[i].height - whole[i].height) > 0.01F) {
            std::println(
                stderr, "cairo_text_renderer_test: FAIL: spacing {}: caret {} of \"{}\" at {},{} kept and {},{} whole", spacing, i, text,
                kept[i].x, kept[i].y, whole[i].x, whole[i].y
            );
            return 1;
          }
        }
      }
    }
    return 0;
  }

  // A tab character spans TextFont::tabWidth space advances, and the caret stops follow the drawn tab.
  int tabWidthCase(CairoTextRenderer& renderer) {
    TextFont font{FontWeight::Normal};
    font.family = "monospace";
    constexpr float width = 1000.0F;
    const float advance = stopsOf(renderer, "  ", width, font)[2].x / 2.0F;
    if (advance < 1.0F) {
      std::println(stderr, "cairo_text_renderer_test: FAIL: space advance {}", advance);
      return 1;
    }
    for (const auto [columns, expected] : {std::pair{0, 8}, std::pair{2, 2}, std::pair{4, 4}, std::pair{8, 8}}) {
      font.tabWidth = columns;
      for (const bool hang : {false, true}) {
        font.hangWraps = hang;
        const auto stops = stopsOf(renderer, "\tx", width, font);
        const auto twice = stopsOf(renderer, "\t\tx", width, font);
        if (std::abs(stops[1].x - expected * advance) > 0.5F || std::abs(twice[2].x - 2 * expected * advance) > 0.5F) {
          std::println(
              stderr, "cairo_text_renderer_test: FAIL: tabWidth {} hang {} puts x at {} and {}, want {} and {}", columns,
              hang, stops[1].x, twice[2].x, expected * advance, 2 * expected * advance
          );
          return 1;
        }
      }
    }
    return 0;
  }

  // Line spacing scales the row height; carets, text height and stacked rows follow the same layout.
  int lineSpacingCase(CairoTextRenderer& renderer) {
    constexpr std::string_view text = "one\ntwo\nthree";
    constexpr float factor = 1.5F;
    TextFont plain{FontWeight::Normal};
    plain.family = "monospace";
    for (const bool hang : {false, true}) {
      for (const float width : {1000.0F, 0.0F}) {
        plain.hangWraps = hang;
        TextFont spaced = plain;
        spaced.lineSpacing = factor;
        const auto base = stopsOf(renderer, text, width, plain);
        const auto tall = stopsOf(renderer, text, width, spaced);
        const std::size_t third = text.find("three");
        const auto baseMetrics = renderer.measure(1.0F, text, 13.0F, plain, width);
        const auto tallMetrics = renderer.measure(1.0F, text, 13.0F, spaced, width);
        const float baseHeight = baseMetrics.bottom - baseMetrics.top;
        const float tallHeight = tallMetrics.bottom - tallMetrics.top;
        const std::size_t second = text.find("two");
        const float pitch = base[third].y - base[second].y;
        // Pango scales the pitch between rows and leaves the first row where it was.
        if (std::abs(tallHeight - (baseHeight + 2.0F * (factor - 1.0F) * pitch)) > 1.0F
            || std::abs(tall[second].y - base[second].y * factor) > 1.0F
            || std::abs(tall[third].y - base[third].y * factor) > 1.0F
            || std::abs(tall[third].height - base[third].height) > 0.5F) {
          std::println(
              stderr,
              "cairo_text_renderer_test: FAIL: lineSpacing {} hang {} width {}: height {} -> {}, third caret y {} -> {}, "
              "caret height {} -> {}",
              factor, hang, width, baseHeight, tallHeight, base[third].y, tall[third].y, base[third].height,
              tall[third].height
          );
          return 1;
        }
      }
    }
    // Paragraphs with different indents shape as separate blocks; every row still takes the factor.
    constexpr std::string_view indented = "one\n  two\n    three\n    four\n  five";
    for (const float spacing : {0.9F, 1.25F}) {
      TextFont flat = plain;
      flat.hangWraps = false;
      flat.lineSpacing = spacing;
      TextFont blocks = flat;
      blocks.hangWraps = true;
      const auto whole = stopsOf(renderer, indented, 1000.0F, flat);
      const auto split = stopsOf(renderer, indented, 1000.0F, blocks);
      for (const std::string_view word : {"two", "three", "four", "five"}) {
        const std::size_t at = indented.find(word);
        if (std::abs(split[at].y - whole[at].y) > 1.0F) {
          std::println(
              stderr, "cairo_text_renderer_test: FAIL: lineSpacing {} blocks: row of '{}' at {} against {} in one layout",
              spacing, word, split[at].y, whole[at].y
          );
          return 1;
        }
      }
    }
    return 0;
  }

  // The empty last line holds no byte: a span of nothing at the text's end sets the gap above it.
  int endGapCase(CairoTextRenderer& renderer) {
    constexpr std::string_view text = "Title\n\n\tnext\n";
    for (const bool hang : {false, true}) {
      TextFont plain{FontWeight::Normal};
      plain.hangWraps = hang;
      plain.spans = std::make_shared<const TextSpans>(TextSpans{{.first = 0, .last = UINT32_MAX}});
      TextFont gap = plain;
      gap.spans = std::make_shared<const TextSpans>(
          TextSpans{{.first = 0, .last = UINT32_MAX}, {.first = 13, .last = 13, .above = 16.0F}}
      );
      const auto before = stopsOf(renderer, text, 220.0F, plain);
      const auto after = stopsOf(renderer, text, 220.0F, gap);
      const float moved = after[13].y - before[13].y;
      if (std::abs(moved - 16.0F) > 1.0F || std::abs(after[8].y - before[8].y) > 0.5F
          || std::abs(after[13].height - before[13].height) > 0.5F) {
        std::println(
            stderr, "cairo_text_renderer_test: FAIL: hang {}: the empty last line moved {} of 16, its height {} -> {}", hang,
            moved, before[13].height, after[13].height
        );
        return 1;
      }
    }
    return 0;
  }

  // The summed coverage of `raster` in the columns [from, to) of the text's frame (x from the text origin).
  long markInk(const TextAlphaRaster& raster, float from, float to) {
    long sum = 0;
    for (int y = 0; y < raster.height; ++y) {
      for (int x = 0; x < raster.width; ++x) {
        const float at = static_cast<float>(x) + raster.left * raster.scale;
        if (at >= from - 0.01F && at < to - 0.01F) {
          sum += raster.alpha[static_cast<std::size_t>(y) * static_cast<std::size_t>(raster.width) + static_cast<std::size_t>(x)];
        }
      }
    }
    return sum;
  }

  // Shown whitespace never moves text (any font), and its marks fill the cells of the spaces and tabs they stand for.
  int showWhitespaceCase(CairoTextRenderer& renderer) {
    constexpr std::string_view text = "a b\tc";
    for (const char* family : {"monospace", "Inter"}) {
      TextFont none{FontWeight::Normal};
      none.family = family;
      TextFont all = none;
      all.showWhitespace = ShowWhitespace::All;
      TextFont trailing = none;
      trailing.showWhitespace = ShowWhitespace::Trailing;
      for (const bool hang : {false, true}) {
        for (const float width : {1000.0F, 20.0F}) {
          none.hangWraps = all.hangWraps = trailing.hangWraps = hang;
          const auto base = renderer.measure(1.0F, text, 13.0F, none, width);
          const auto plain = stopsOf(renderer, text, width, none);
          for (const TextFont* font : {&all, &trailing}) {
            const auto metrics = renderer.measure(1.0F, text, 13.0F, *font, width);
            const auto stops = stopsOf(renderer, text, width, *font);
            bool same = metrics.width == base.width && metrics.lineCount == base.lineCount
                && metrics.top == base.top && metrics.bottom == base.bottom && stops.size() == plain.size();
            for (std::size_t i = 0; same && i < stops.size(); ++i) {
              same = stops[i].x == plain[i].x && stops[i].y == plain[i].y && stops[i].height == plain[i].height;
            }
            if (!same) {
              std::println(
                  stderr, "cairo_text_renderer_test: FAIL: {} showing whitespace ({}) hang {} width {} moved text",
                  family, static_cast<int>(font->showWhitespace), hang, width
              );
              return 1;
            }
          }
        }
      }

      const auto stops = stopsOf(renderer, text, 1000.0F, none);
      const auto cell = [&](const std::vector<TextCursorStop>& at, std::size_t byte) {
        return std::pair{at[byte].x, at[byte + 1].x};
      };
      const auto ink = [&](const TextAlphaRaster& raster, const std::vector<TextCursorStop>& at, std::size_t byte) {
        const auto [from, to] = cell(at, byte);
        return markInk(raster, from, to);
      };
      if (renderer.rasterizeWhitespaceMarks(1.0F, text, 13.0F, none).width != 0) {
        std::println(stderr, "cairo_text_renderer_test: FAIL: {} marks drawn with whitespace hidden", family);
        return 1;
      }
      // a=0 ' '=1 b=2 '\t'=3 c=4
      const auto everything = renderer.rasterizeWhitespaceMarks(1.0F, text, 13.0F, all);
      if (ink(everything, stops, 1) <= 0 || ink(everything, stops, 3) <= 0 || ink(everything, stops, 0) != 0
          || ink(everything, stops, 2) != 0 || ink(everything, stops, 4) != 0) {
        std::println(
            stderr, "cairo_text_renderer_test: FAIL: {} marks do not fill the space and tab cells (ink {} {} {} {} {})",
            family, ink(everything, stops, 0), ink(everything, stops, 1), ink(everything, stops, 2),
            ink(everything, stops, 3), ink(everything, stops, 4)
        );
        return 1;
      }
      if (renderer.rasterizeWhitespaceMarks(1.0F, text, 13.0F, trailing).width != 0) {
        std::println(stderr, "cairo_text_renderer_test: FAIL: {} trailing marks drawn without a trailing run", family);
        return 1;
      }

      // a=0 ' '=1 b=2 ' '=3 '\t'=4: only the run after `b` is trailing.
      constexpr std::string_view tail = "a b \t";
      const auto tailStops = stopsOf(renderer, tail, 1000.0F, none);
      const auto end = renderer.rasterizeWhitespaceMarks(1.0F, tail, 13.0F, trailing);
      if (ink(end, tailStops, 3) <= 0 || ink(end, tailStops, 4) <= 0 || ink(end, tailStops, 0) != 0
          || ink(end, tailStops, 1) != 0 || ink(end, tailStops, 2) != 0) {
        std::println(
            stderr, "cairo_text_renderer_test: FAIL: {} trailing marks are not limited to the trailing run", family
        );
        return 1;
      }
    }
    return 0;
  }

  // Large type whose look keeps changing is found in its family's own files: it measures as it does with all of them,
  // and a letter the family lacks still comes from another.
  int changingLookCase() {
    const TextFont font{.weight = FontWeight::Medium, .family = "Inter"};
    const auto sizeOf = [](int step) { return 200.0F + static_cast<float>(step); };
    CairoTextRenderer changing;
    changing.initialize(nullptr, nullptr);
    for (int step = 0; step < 20; ++step) {
      for (const std::string_view text : {"12:45", "\u0967\u0968:45"}) {
        CairoTextRenderer fresh;
        fresh.initialize(nullptr, nullptr);
        if (!sameMetrics(
                changing.measure(1.0F, text, sizeOf(step), font), fresh.measure(1.0F, text, sizeOf(step), font)
            )) {
          std::println(stderr, "cairo_text_renderer: '{}' measures differently at step {}", text, step);
          return 1;
        }
        const auto line = changing.measureFont(1.0F, sizeOf(step), font);
        const auto wanted = fresh.measureFont(1.0F, sizeOf(step), font);
        if (!sameMetrics(line, wanted)
            || !sameMetrics(changing.measureFont(1.0F, sizeOf(step), font, false), wanted)
            || std::abs(line.capHeight - wanted.capHeight) > 0.01F) {
          std::println(stderr, "cairo_text_renderer: the line measures differently at step {}", step);
          return 1;
        }
      }
    }
    return 0;
  }
}  // namespace

TEST_MAIN(cairo_text_renderer) {
  if (const int rc = changingLookCase(); rc != 0) {
    return rc;
  }
  CairoTextRenderer renderer;
  renderer.initialize(nullptr, nullptr);

  if (const int rc = scaleKeyedCacheCase(renderer); rc != 0) {
    return rc;
  }
  if (const int rc = trackingCase(renderer); rc != 0) {
    return rc;
  }
  if (const int rc = sensitiveCase(renderer); rc != 0) {
    return rc;
  }
  if (const int rc = caretWalkCase(); rc != 0) {
    return rc;
  }
  if (const int rc = hangWrapsCase(renderer); rc != 0) {
    return rc;
  }
  if (const int rc = hangKeptCase(renderer); rc != 0) {
    return rc;
  }
  if (const int rc = tabWidthCase(renderer); rc != 0) {
    return rc;
  }
  if (const int rc = lineSpacingCase(renderer); rc != 0) {
    return rc;
  }
  if (const int rc = showWhitespaceCase(renderer); rc != 0) {
    return rc;
  }
  if (const int rc = endGapCase(renderer); rc != 0) {
    return rc;
  }
  return wrappingBoundaryCase(renderer);
}
