#include "shell/osk/osk_accents.h"

#include <algorithm>
#include <array>
#include <utility>
#include <xkbcommon/xkbcommon.h>

namespace {

  // The letters of the CLDR exemplar sets of the languages with an XKB layout, filed under the letter of their Unicode
  // decomposition, or by hand where they have none.
  constexpr std::array<std::pair<char32_t, std::u32string_view>, 24> kAccents{{
      {U'a', U"àáâäæãåāăą"}, {U'b', U"ɓ"},     {U'c', U"çćčĉċ"},    {U'd', U"ðđďḋɗɖ"},    {U'e', U"èéêëēėęěẹəɛ"},
      {U'f', U"ḟƒ"},         {U'g', U"ğĝġģǧ"}, {U'h', U"ħĥḥȟ"},     {U'i', U"ìíîïīįĩịı"}, {U'j', U"ĵ"},
      {U'k', U"ķƙĸ"},        {U'l', U"łĺļľḷ"}, {U'm', U"ṁḿ"},       {U'n', U"ñńňņŋṅǹ"},   {U'o', U"òóôöõøōœőọơɔ"},
      {U'p', U"ṗ"},          {U'r', U"řŕ"},    {U's', U"ßśšşșŝṡṣ"}, {U't', U"þťţțŧṫ"},    {U'u', U"ùúûüūůűųŭũụư"},
      {U'v', U"ʋ"},          {U'w', U"ŵẁẃẅ"},  {U'y', U"ýÿŷỳƴ"},    {U'z', U"žźżʒ"},
  }};

  // CLDR 48 (ICU 78) standard exemplar letters beyond ASCII, of the interface languages written in Latin.
  constexpr std::array<std::pair<std::string_view, std::u32string_view>, 17> kLanguages{{
      {"ca", U"àçèéíïòóúü"},
      {"cs", U"áéíóúýčďěňřšťůž"},
      {"de", U"ßäöü"},
      {"es", U"áéíñóúü"},
      {"fr", U"àâæçèéêëîïôùûüÿœ"},
      {"gl", U"áéíïñóúü"},
      {"hu", U"áéíóöúüőű"},
      {"it", U"àèéìòù"},
      {"ku", U"çêîûş"},
      {"nl", U"áäéëíïóöúü"},
      {"nn", U"àåæéòóôø"},
      {"pl", U"óąćęłńśźż"},
      {"pt", U"àáâãçéêíòóôõú"},
      {"ro", U"âîășț"},
      {"sv", U"àäåéö"},
      {"tr", U"çöüğışİ"},
      {"vi", U"àáâãèéêìíòóôõùúýăđĩũơư"},
  }};

  char32_t cased(char32_t letter, xkb_keysym_t (*change)(xkb_keysym_t)) noexcept {
    const char32_t out = xkb_keysym_to_utf32(change(xkb_utf32_to_keysym(letter)));
    return out != 0 ? out : letter;
  }

} // namespace

char32_t oskLower(char32_t letter) noexcept { return cased(letter, xkb_keysym_to_lower); }

std::vector<char32_t> oskAccents(char32_t letter, std::u32string_view shown, std::u32string_view preferred) {
  const char32_t base = oskLower(letter);
  const auto* const entry = std::ranges::find(kAccents, base, [](const auto& e) { return e.first; });
  std::vector<char32_t> out;
  if (entry == kAccents.end()) {
    return out;
  }
  for (const char32_t accent : entry->second) {
    if (shown.find(accent) == std::u32string_view::npos) {
      out.push_back(accent);
    }
  }
  std::ranges::stable_partition(out, [preferred](char32_t accent) {
    return preferred.find(accent) != std::u32string_view::npos;
  });
  if (base != letter) {
    for (char32_t& accent : out) {
      const char32_t capital = cased(accent, xkb_keysym_to_upper);
      // One without a capital, or whose capital is the plain letter (dotless i), has no place beside capitals.
      accent = capital == accent || capital == letter ? 0 : capital;
    }
    std::erase(out, 0);
  }
  if (out.size() > kOskMaxAccents) {
    out.resize(kOskMaxAccents);
  }
  return out;
}

std::u32string_view oskLanguageLetters(std::string_view language) noexcept {
  const std::string_view base = language.substr(0, language.find_first_of("-_"));
  const auto* const entry = std::ranges::find(kLanguages, base, [](const auto& e) { return e.first; });
  return entry != kLanguages.end() ? entry->second : std::u32string_view();
}
