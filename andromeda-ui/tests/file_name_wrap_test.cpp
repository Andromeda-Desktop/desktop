#include "design_tokens.h"
#include "tests/test_main.h"
#include "tokens/files.h"
#include "ui/files/file_format.h"

#include <pango/pangocairo.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <string_view>

TEST_MAIN(file_name_wrap) {
  PangoFontMap* map = pango_cairo_font_map_get_default();
  PangoContext* context = pango_font_map_create_context(map);
  PangoLayout* layout = pango_layout_new(context);
  PangoFontDescription* font = pango_font_description_from_string("Sans Medium");
  constexpr std::array names{"setup-1.2.3.tar.gz", "invoice-0412.pdf", "IMG_4001.png"};
  int failures = 0;
  for (int scale : {1, 2}) {
    pango_font_description_set_absolute_size(font, Tokens::typeCaption.size * scale * PANGO_SCALE);
    pango_layout_set_font_description(layout, font);
    pango_layout_set_width(layout, static_cast<int>((Tokens::componentFilesLabelWidth - 2 * Tokens::spaceP4) * scale * PANGO_SCALE));
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_MIDDLE);
    pango_layout_set_height(layout, -2);
    const auto longName = fileNameWrapMarkup(std::string(120, 'm') + ".png", true);
    pango_layout_set_markup(layout, longName.c_str(), -1);
    int width = 0;
    pango_layout_get_pixel_size(layout, &width, nullptr);
    if (!pango_layout_is_ellipsized(layout) || width * PANGO_SCALE > pango_layout_get_width(layout)) {
      std::fprintf(stderr, "a long single word overflowed the icon at scale %d\n", scale);
      ++failures;
    }
    for (std::string_view name : names) {
      const auto markup = fileNameWrapMarkup(name, true);
      pango_layout_set_markup(layout, markup.c_str(), -1);
      const std::string_view text = pango_layout_get_text(layout);
      const auto extension = text.rfind('.');
      if (extension == text.npos || !text.ends_with(name.substr(name.rfind('.'))) ||
          pango_layout_get_line_count(layout) > 2 || pango_layout_is_ellipsized(layout)) {
        std::fprintf(stderr, "%.*s lost its extension or did not fit two lines at scale %d\n",
                     static_cast<int>(name.size()), name.data(), scale);
        ++failures;
      }
      for (int i = 0; i < pango_layout_get_line_count(layout); ++i) {
        const auto* line = pango_layout_get_line_readonly(layout, i);
        const auto n = static_cast<std::size_t>(line->start_index + line->length);
        if (n >= text.size()) {
          continue;
        }
        const auto before = text.substr(0, n);
        if (n > extension || !(before.ends_with('-') || before.ends_with('_') || before.ends_with('.') ||
                               before.ends_with(' ') || before.ends_with("\342\200\213"))) {
          std::fprintf(stderr, "%.*s split in a word at scale %d, byte %zu\n",
                       static_cast<int>(name.size()), name.data(), scale, n);
          ++failures;
        }
      }
    }
  }
  pango_font_description_free(font);
  g_object_unref(layout);
  g_object_unref(context);
  return failures == 0 ? 0 : 1;
}
