#include "render/text/family_fonts.h"

#include <cstddef>
#include <fontconfig/fontconfig.h>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>
#include <set>

namespace {

  // Setting a map up costs a few searches: a family gets its own only when more than a handful of looks came by.
  constexpr int kLooks = 6;
  constexpr std::size_t kFamilies = 4;

  template <auto Free> struct Freed {
    template <typename T> void operator()(T* held) const noexcept { Free(held); }
  };
  using Pattern = std::unique_ptr<FcPattern, Freed<FcPatternDestroy>>;
  using FontSet = std::unique_ptr<FcFontSet, Freed<FcFontSetDestroy>>;
  using ObjectSet = std::unique_ptr<FcObjectSet, Freed<FcObjectSetDestroy>>;
  using CharSet = std::unique_ptr<FcCharSet, Freed<FcCharSetDestroy>>;
  using FontConfig = std::unique_ptr<FcConfig, Freed<FcConfigDestroy>>;

  Pattern patternOf(const std::string& family) {
    Pattern pattern(FcPatternCreate());
    FcPatternAddString(pattern.get(), FC_FAMILY, reinterpret_cast<const FcChar8*>(family.c_str()));
    return pattern;
  }

  std::string fileOf(const FcPattern* font) {
    FcChar8* file = nullptr;
    return FcPatternGetString(font, FC_FILE, 0, &file) == FcResultMatch ? reinterpret_cast<const char*>(file) : "";
  }

} // namespace

struct FamilyFonts::Family {
  ~Family() { drop(); }

  std::string look;
  int looks = 0;
  bool tried = false;
  PangoFontMap* map = nullptr;
  PangoContext* context = nullptr;
  // What every font of the family has.
  CharSet covers;

  void drop() {
    g_clear_object(&context);
    g_clear_object(&map);
  }

  void open(PangoContext* shared, const std::string& family) {
    const ObjectSet wanted(FcObjectSetBuild(FC_FILE, FC_CHARSET, nullptr));
    const FontSet fonts(FcFontList(nullptr, patternOf(family).get(), wanted.get()));
    std::set<std::string> files;
    for (int i = 0; fonts && i < fonts->nfont; ++i) {
      FcCharSet* chars = nullptr;
      const std::string file = fileOf(fonts->fonts[i]);
      if (file.empty() || FcPatternGetCharSet(fonts->fonts[i], FC_CHARSET, 0, &chars) != FcResultMatch) {
        return;
      }
      files.insert(file);
      covers.reset(covers ? FcCharSetIntersect(covers.get(), chars) : FcCharSetCopy(chars));
    }
    // A rule of the user may put another family in this one's place.
    const Pattern asked = patternOf(family);
    FcConfigSubstitute(nullptr, asked.get(), FcMatchPattern);
    FcDefaultSubstitute(asked.get());
    FcResult result = FcResultNoMatch;
    const Pattern found(FcFontMatch(nullptr, asked.get(), &result));
    if (!found || !files.contains(fileOf(found.get()))) {
      return;
    }
    const FontConfig rules(FcInitLoadConfig());
    if (!rules) {
      return;
    }
    for (const std::string& file : files) {
      if (!FcConfigAppFontAddFile(rules.get(), reinterpret_cast<const FcChar8*>(file.c_str()))) {
        return;
      }
    }
    map = pango_cairo_font_map_new();
    pango_fc_font_map_set_config(PANGO_FC_FONT_MAP(map), rules.get());
    context = pango_font_map_create_context(map);
    pango_context_set_base_dir(context, pango_context_get_base_dir(shared));
    pango_cairo_context_set_font_options(context, pango_cairo_context_get_font_options(shared));
  }

  [[nodiscard]] bool holds(std::string_view text) const {
    const auto* at = reinterpret_cast<const FcChar8*>(text.data());
    auto left = static_cast<int>(text.size());
    while (left > 0) {
      FcChar32 letter = 0;
      const int length = FcUtf8ToUcs4(at, &letter, left);
      if (length <= 0 || !FcCharSetHasChar(covers.get(), letter)) {
        return false;
      }
      at += length;
      left -= length;
    }
    return true;
  }
};

FamilyFonts::FamilyFonts() = default;
FamilyFonts::~FamilyFonts() = default;

PangoContext* FamilyFonts::contextFor(
    PangoContext* shared, const std::string& family, const std::string& look, std::string_view text
) {
  auto at = m_families.find(family);
  if (at == m_families.end()) {
    if (m_families.size() == kFamilies) {
      m_families.clear();
    }
    at = m_families.emplace(family, std::make_unique<Family>()).first;
  }
  Family& own = *at->second;
  if (own.look != look) {
    own.look = look;
    ++own.looks;
  }
  if (!own.tried && own.looks > kLooks) {
    own.tried = true;
    own.open(shared, family);
  }
  return own.context != nullptr && own.holds(text) ? own.context : shared;
}

void FamilyFonts::clear() { m_families.clear(); }

void FamilyFonts::trim() {
  for (const auto& [name, own] : m_families) {
    if (own->map != nullptr) {
      pango_fc_font_map_cache_clear(PANGO_FC_FONT_MAP(own->map));
    }
  }
}
