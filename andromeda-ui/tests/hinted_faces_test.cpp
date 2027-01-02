#include "render/text/hinted_faces.h"
#include "tests/test_main.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <fontconfig/fontconfig.h>
#include <pango/pangocairo.h>
#include <string>

// A variable font drawn from its own faces has the pixels Cairo gives it, whatever size or weight came before, and a
// face that is not used any more closes.
TEST_MAIN(hinted_faces) {
  constexpr int kSide = 96;
  int failed = 0;
  const auto check = [&failed](bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failed;
    }
  };
  FcPattern* wanted = FcPatternCreate();
  FcPatternAddBool(wanted, FC_VARIABLE, FcTrue);
  FcObjectSet* objects = FcObjectSetBuild(FC_FAMILY, nullptr);
  FcFontSet* found = FcFontList(nullptr, wanted, objects);
  std::string family;
  FcChar8* name = nullptr;
  for (int i = 0; i < found->nfont && family.empty(); ++i) {
    if (FcPatternGetString(found->fonts[i], FC_FAMILY, 0, &name) == FcResultMatch) {
      family = reinterpret_cast<const char*>(name);
    }
  }
  FcFontSetDestroy(found);
  FcObjectSetDestroy(objects);
  FcPatternDestroy(wanted);
  if (family.empty()) {
    std::fprintf(stderr, "no variable font on this computer: nothing to compare\n");
    return 0;
  }

  PangoFontMap* map = pango_cairo_font_map_new();
  PangoContext* context = pango_font_map_create_context(map);
  cairo_font_options_t* options = cairo_font_options_create();
  cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_GRAY);
  cairo_font_options_set_hint_style(options, CAIRO_HINT_STYLE_SLIGHT);
  pango_cairo_context_set_font_options(context, options);
  cairo_font_options_destroy(options);

  HintedFaces faces;
  std::size_t own = 0;
  std::size_t different = 0;
  for (const char* letter : {"a", "g", "W", "8", "@", "e"}) {
    for (const char* look : {" 18.19px", " Semi-Bold 23.152px", " 46.305px", " Semi-Bold 18.19px"}) {
      PangoLayout* layout = pango_layout_new(context);
      PangoFontDescription* description = pango_font_description_from_string((family + look).c_str());
      pango_layout_set_font_description(layout, description);
      pango_font_description_free(description);
      pango_layout_set_text(layout, letter, -1);
      const auto* run = static_cast<const PangoGlyphItem*>(pango_layout_get_line_readonly(layout, 0)->runs->data);
      PangoFont* font = run->item->analysis.font;
      cairo_scaled_font_t* scaled = pango_cairo_font_get_scaled_font(PANGO_CAIRO_FONT(font));
      const unsigned glyph = run->glyphs->glyphs[0].glyph;
      for (int phase = 0; phase < 4; ++phase) {
        const double shift = phase / 4.0;
        const auto drawn = faces.draw(font, scaled, glyph, shift);
        if (!drawn) {
          continue;
        }
        ++own;
        cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_A8, kSide, kSide);
        cairo_t* cr = cairo_create(surface);
        cairo_set_scaled_font(cr, scaled);
        const cairo_glyph_t at{.index = glyph, .x = 20.0 + shift, .y = 60.0};
        cairo_show_glyphs(cr, &at, 1);
        cairo_destroy(cr);
        cairo_surface_flush(surface);
        const unsigned char* pixels = cairo_image_surface_get_data(surface);
        const int stride = cairo_image_surface_get_stride(surface);
        bool same = true;
        for (int y = 0; y < kSide; ++y) {
          for (int x = 0; x < kSide; ++x) {
            const int column = x - 20 - drawn->left;
            const int row = y - 60 - drawn->top;
            const bool inside = column >= 0 && column < drawn->width && row >= 0 && row < drawn->height;
            same = same && pixels[y * stride + x] == (inside ? drawn->pixels[row * drawn->pitch + column] : 0);
          }
        }
        cairo_surface_destroy(surface);
        different += same ? 0 : 1;
      }
      g_object_unref(layout);
    }
  }
  std::fprintf(stderr, "%s: %zu pictures, %zu different, %zu faces\n", family.c_str(), own, different, faces.size());
  check(own > 0, "no glyph of a variable font was drawn from its own face");
  check(different == 0, "a glyph differs from Cairo's");
  check(faces.size() >= 2 && faces.size() <= 4, "one face for each shape");
  faces.closeUnusedBefore(std::chrono::steady_clock::now());
  check(faces.size() == 0, "an unused face stays open");
  g_object_unref(context);
  g_object_unref(map);
  return failed;
}
