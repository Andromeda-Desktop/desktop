#include "render/text/hinted_faces.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fontconfig/fontconfig.h>
#include <fstream>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
  // What `faces` draws for an 'a' of the font file at `path`; empty when Cairo has to draw it.
  std::vector<std::uint8_t> letter(HintedFaces& faces, PangoContext* context, const std::string& family, float size) {
    PangoLayout* layout = pango_layout_new(context);
    PangoFontDescription* description = pango_font_description_from_string(family.c_str());
    pango_font_description_set_absolute_size(description, size * PANGO_SCALE);
    pango_layout_set_font_description(layout, description);
    pango_font_description_free(description);
    pango_layout_set_text(layout, "a", -1);
    const auto* run = static_cast<const PangoGlyphItem*>(pango_layout_get_line_readonly(layout, 0)->runs->data);
    PangoFont* font = run->item->analysis.font;
    std::vector<std::uint8_t> pixels;
    if (const auto drawn = faces.draw(
            font, pango_cairo_font_get_scaled_font(PANGO_CAIRO_FONT(font)), run->glyphs->glyphs[0].glyph, 0.0
        )) {
      for (int row = 0; row < drawn->height; ++row) {
        const std::uint8_t* line = drawn->pixels + static_cast<std::ptrdiff_t>(row) * drawn->pitch;
        pixels.insert(pixels.end(), line, line + drawn->width);
      }
    }
    g_object_unref(layout);
    return pixels;
  }
} // namespace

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

  // `opsz` stays the same: one face, whatever the size.
  const std::string fixed = family + " @opsz=14,wght=400";
  std::size_t most = 0;
  const std::vector<std::uint8_t> first = letter(faces, context, fixed, 20.0F);
  for (int step = 0; step < 200; ++step) {
    letter(faces, context, fixed, 12.0F + static_cast<float>(step) / 8.0F);
    most = std::max(most, faces.openSizes());
  }
  std::fprintf(stderr, "200 sizes: %zu faces, at most %zu sizes open\n", faces.size(), most);
  check(faces.size() == 1 && most <= 8, "a face keeps every size it was drawn at");
  check(letter(faces, context, fixed, 20.0F) == first, "a size that was closed draws something else");

  // The font's file gets other content under its path, as an update does it: the scaled font stays the same one.
  namespace fs = std::filesystem;
  PangoLayout* layout = pango_layout_new(context);
  PangoFontDescription* description = pango_font_description_from_string(fixed.c_str());
  pango_layout_set_font_description(layout, description);
  pango_font_description_free(description);
  pango_layout_set_text(layout, "a", -1);
  FcPattern* pattern = nullptr;
  g_object_get(
      static_cast<const PangoGlyphItem*>(pango_layout_get_line_readonly(layout, 0)->runs->data)->item->analysis.font,
      "pattern", &pattern, nullptr
  );
  FcChar8* installed = nullptr;
  FcPatternGetString(pattern, FC_FILE, 0, &installed);
  const fs::path dir = fs::temp_directory_path() / ("hinted_faces." + std::to_string(::getpid()));
  const fs::path file = dir / "font";
  fs::create_directory(dir);
  fs::copy_file(reinterpret_cast<const char*>(installed), file);
  g_object_unref(layout);
  FcConfig* config = FcConfigCreate();
  FcConfigAppFontAddFile(config, reinterpret_cast<const FcChar8*>(file.c_str()));
  PangoFontMap* ownMap = pango_cairo_font_map_new();
  pango_fc_font_map_set_config(PANGO_FC_FONT_MAP(ownMap), config);
  PangoContext* ownContext = pango_font_map_create_context(ownMap);
  pango_cairo_context_set_font_options(ownContext, pango_cairo_context_get_font_options(context));
  HintedFaces replaced;
  const std::vector<std::uint8_t> before = letter(replaced, ownContext, fixed, 20.0F);
  check(!before.empty(), "the copied font is not drawn from its own face");
  replaced.fontsChanged();
  check(replaced.size() == 1, "a refresh closes the face of a file that is the same");
  fs::copy_file(file, dir / "next");
  fs::rename(dir / "next", file);
  check(letter(replaced, ownContext, fixed, 20.0F) == before && replaced.size() == 1, "a new file counts before a refresh");
  replaced.fontsChanged();
  check(replaced.size() == 0, "a refresh keeps the face of a replaced file");
  check(letter(replaced, ownContext, fixed, 20.0F) == before, "the same content in a new file draws something else");
  std::ofstream(dir / "next") << "not a font";
  fs::rename(dir / "next", file);
  replaced.fontsChanged();
  check(letter(replaced, ownContext, fixed, 20.0F).empty(), "a refresh still draws the old content");
  fs::remove_all(dir);
  g_object_unref(ownContext);
  g_object_unref(ownMap);
  FcConfigDestroy(config);
  g_object_unref(context);
  g_object_unref(map);
  return failed;
}
