#include "util/string_utils.h"

#include <glib.h>

namespace StringUtils {

  std::string foldForSearch(std::string_view s) {
    if (!g_utf8_validate(s.data(), static_cast<gssize>(s.size()), nullptr)) {
      return toLower(s);
    }
    // Turkish dotted capital I and dotless small i fold to "i̇" and "ı" by default, so neither
    // matches the "i" or "I" people type. Treat all four as plain "i" for searching.
    std::string text = replaceAll(replaceAll(s, "İ", "i"), "ı", "i");
    gchar* folded = g_utf8_casefold(text.data(), static_cast<gssize>(text.size()));
    // Locale-unaware lowercasing of "İ" (e.g. g_utf8_strdown) gives "i" + U+0307 combining dot above.
    text = replaceAll(folded, "i̇", "i");
    g_free(folded);
    // Compose, so precomposed and decomposed spellings of the same text compare equal.
    gchar* normalized = g_utf8_normalize(text.data(), static_cast<gssize>(text.size()), G_NORMALIZE_DEFAULT_COMPOSE);
    if (normalized == nullptr) {
      return text;
    }
    std::string out(normalized);
    g_free(normalized);
    return out;
  }

  std::optional<std::string> quoteForTyping(std::string_view text) {
    if (!g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr)) {
      return std::nullopt;
    }
    std::string out = "'";
    for (std::size_t i = 0; i < text.size(); ++i) {
      const auto byte = static_cast<unsigned char>(text[i]);
      // C0 and DEL, and C1 as UTF-8 has them (U+0080 to U+009F).
      if (byte < 0x20U || byte == 0x7FU
          || (byte == 0xC2U && i + 1 < text.size() && static_cast<unsigned char>(text[i + 1]) < 0xA0U)) {
        return std::nullopt;
      }
      if (text[i] == '\\' || text[i] == '\'') {
        out += {'\'', '\\', text[i], '\''};
      } else {
        out += text[i];
      }
    }
    return out + '\'';
  }

} // namespace StringUtils
