#include "ui/letter_icon.h"

#include "core/files/resource_paths.h"
#include "render/text/font_registry.h"
#include "util/bounded_cache.h"

#include <algorithm>
#include <array>
#include <cairo.h>
#include <cstdint>
#include <fontconfig/fontconfig.h>
#include <format>
#include <glib.h>
#include <iterator>
#include <memory>
#include <mutex>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>
#include <utility>

namespace {

  // Light, middle and deep of one hue, and its shadow.
  struct Hue {
    const char* light;
    const char* middle;
    const char* deep;
    const char* shadow;
  };
  constexpr std::array<Hue, 8> kHues{{
      {.light = "#8f9bff", .middle = "#5a5fe0", .deep = "#3a35a8", .shadow = "#15124f"},
      {.light = "#7cc4ff", .middle = "#3d86e6", .deep = "#2a52b8", .shadow = "#0c2054"},
      {.light = "#6fe3d6", .middle = "#2fa9b5", .deep = "#1f6f94", .shadow = "#08313f"},
      {.light = "#8fe39a", .middle = "#3fae78", .deep = "#23797a", .shadow = "#08352f"},
      {.light = "#ffd277", .middle = "#f2a33c", .deep = "#d8692f", .shadow = "#5a2208"},
      {.light = "#ffab86", .middle = "#ee6a52", .deep = "#bd3a5b", .shadow = "#4d0f26"},
      {.light = "#ff9fb8", .middle = "#e5558a", .deep = "#a3307f", .shadow = "#430d3a"},
      {.light = "#c9a2ff", .middle = "#9360e0", .deep = "#5f3bb4", .shadow = "#230f55"},
  }};

  // The drawing on the 256 canvas of our app icons (rulebook 10): a key, its raised top, the letter with its shadow.
  // {0}-{3} are the hue, {4} the letter's path, {5} its place and {6} the width that rounds its corners, {7} the width
  // inside its lit edge.
  constexpr const char* kSvg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="128" height="128" viewBox="0 0 256 256"><defs>)svg"
      R"svg(<path id="key" d="M68 18h120a50 50 0 0 1 50 50v122a50 50 0 0 1-50 50H68a50 50 0 0 1-50-50V68a50 50 0 0 1 50-50z"/>)svg"
      R"svg(<path id="top" d="M78 24h100a40 40 0 0 1 40 40v96a40 40 0 0 1-40 40H78a40 40 0 0 1-40-40V64a40 40 0 0 1 40-40z"/>)svg"
      R"svg(<path id="letter" d="{4}" transform="{5}" stroke-linejoin="round" stroke-linecap="round"/>)svg"
      R"svg(<clipPath id="in-key"><use href="#key"/></clipPath><clipPath id="in-top"><use href="#top"/></clipPath>)svg"
      R"svg(<linearGradient id="side" x2="1" y2="1"><stop stop-color="{1}"/><stop offset=".55" stop-color="{2}"/><stop offset="1" stop-color="{3}"/></linearGradient>)svg"
      R"svg(<linearGradient id="face" x2="1" y2="1"><stop stop-color="{0}"/><stop offset=".75" stop-color="{1}"/></linearGradient>)svg"
      R"svg(<linearGradient id="foot" x2=".2" y2="1"><stop offset=".6" stop-color="{3}" stop-opacity="0"/><stop offset="1" stop-color="{3}"/></linearGradient>)svg"
      R"svg(<linearGradient id="lit" x2=".35" y2="1"><stop stop-color="#fff"/><stop offset=".35" stop-color="#fff" stop-opacity=".25"/><stop offset=".7" stop-color="#fff" stop-opacity="0"/></linearGradient>)svg"
      R"svg(<linearGradient id="ink" gradientUnits="userSpaceOnUse" x1="60" y1="50" x2="200" y2="180"><stop stop-color="#fff"/><stop offset="1" stop-color="#dfe2f4"/></linearGradient>)svg"
      R"svg(<linearGradient id="edge" gradientUnits="userSpaceOnUse" x1="60" y1="50" x2="130" y2="180"><stop stop-color="#fff"/><stop offset=".9" stop-color="#fff" stop-opacity="0"/></linearGradient>)svg"
      R"svg(<filter id="wide" x="-40%" y="-40%" width="180%" height="180%"><feGaussianBlur stdDeviation="9"/></filter>)svg"
      R"svg(<filter id="near" x="-40%" y="-40%" width="180%" height="180%"><feGaussianBlur stdDeviation="4"/></filter>)svg"
      R"svg(<mask id="ink-mask" maskUnits="userSpaceOnUse" width="256" height="256"><use href="#letter" fill="#fff" stroke="#fff" stroke-width="{6}"/></mask>)svg"
      R"svg(<mask id="edge-mask" maskUnits="userSpaceOnUse" width="256" height="256"><use href="#letter" fill="#fff" stroke="#fff" stroke-width="{6}"/><use href="#letter" fill="#000" stroke="#000" stroke-width="{7}" x="1.4" y="2.1"/></mask></defs>)svg"
      R"svg(<use href="#key" fill="url(#side)"/><g clip-path="url(#in-key)"><use href="#key" fill="url(#foot)" opacity=".35"/>)svg"
      R"svg(<use href="#key" fill="none" stroke="url(#lit)" stroke-width="5" opacity=".6"/>)svg"
      R"svg(<use href="#top" y="9" fill="{3}" fill-opacity=".55" filter="url(#wide)"/></g>)svg"
      R"svg(<use href="#top" fill="url(#face)"/><g clip-path="url(#in-top)"><use href="#top" fill="url(#foot)" opacity=".1"/>)svg"
      R"svg(<use href="#top" fill="none" stroke="url(#lit)" stroke-width="5" opacity=".95"/>)svg"
      R"svg(<g opacity=".4" filter="url(#near)"><use href="#letter" x="-2" y="5" fill="{3}" stroke="{3}" stroke-width="{6}"/></g></g>)svg"
      R"svg(<g mask="url(#ink-mask)"><path d="M0 0h256v256H0z" fill="url(#ink)"/></g>)svg"
      R"svg(<g mask="url(#edge-mask)"><path d="M0 0h256v256H0z" fill="url(#edge)"/></g></svg>)svg";

  struct Free {
    void operator()(cairo_surface_t* p) const { cairo_surface_destroy(p); }
    void operator()(cairo_t* p) const { cairo_destroy(p); }
    void operator()(cairo_path_t* p) const { cairo_path_destroy(p); }
    void operator()(cairo_font_options_t* p) const { cairo_font_options_destroy(p); }
    void operator()(PangoLayout* p) const { g_object_unref(p); }
    void operator()(PangoFontDescription* p) const { pango_font_description_free(p); }
    void operator()(char* p) const { g_free(p); }
  };
  template <typename T> using Owned = std::unique_ptr<T, Free>;

  struct Outline {
    std::string path;
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
  };

  // The letter's outline in our bundled Outfit Black; a script that has none takes the system's boldest font.
  Outline outlineOf(const std::string& letter) {
    static const std::string family = text::registerFontFile(paths::assetPath("fonts/Outfit-Black.ttf"));
    const Owned<cairo_surface_t> surface(cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1));
    const Owned<cairo_t> cr(cairo_create(surface.get()));
    const Owned<cairo_font_options_t> options(cairo_font_options_create());
    cairo_font_options_set_hint_metrics(options.get(), CAIRO_HINT_METRICS_OFF);
    cairo_font_options_set_hint_style(options.get(), CAIRO_HINT_STYLE_NONE);
    // A font map of its own: the shared one may have read the fonts before ours was added.
    PangoFontMap* map = pango_cairo_font_map_new();
    if (PANGO_IS_FC_FONT_MAP(map)) {
      pango_fc_font_map_set_config(PANGO_FC_FONT_MAP(map), FcConfigGetCurrent());
    }
    PangoContext* context = pango_font_map_create_context(map);
    pango_cairo_context_set_font_options(context, options.get());
    const Owned<PangoLayout> layout(pango_layout_new(context));
    const Owned<PangoFontDescription> font(pango_font_description_new());
    pango_font_description_set_family(font.get(), family.empty() ? "sans-serif" : (family + ",sans-serif").c_str());
    pango_font_description_set_weight(font.get(), PANGO_WEIGHT_HEAVY);
    pango_font_description_set_absolute_size(font.get(), 100.0 * PANGO_SCALE);
    pango_layout_set_font_description(layout.get(), font.get());
    pango_layout_set_text(layout.get(), letter.c_str(), static_cast<int>(letter.size()));
    Outline out;
    // A box with its code is no letter.
    if (pango_layout_get_unknown_glyphs_count(layout.get()) == 0) {
      pango_cairo_layout_path(cr.get(), layout.get());
      double right = 0.0;
      double bottom = 0.0;
      cairo_path_extents(cr.get(), &out.x, &out.y, &right, &bottom);
      out.width = right - out.x;
      out.height = bottom - out.y;
      const Owned<cairo_path_t> path(cairo_copy_path(cr.get()));
      for (int i = 0; i < path->num_data; i += path->data[i].header.length) {
        const cairo_path_data_t* data = &path->data[i];
        constexpr std::array<char, 4> kVerbs{'M', 'L', 'C', 'Z'}; // in cairo_path_data_type_t's order
        out.path += kVerbs.at(static_cast<std::size_t>(data->header.type));
        for (int point = 1; point < data->header.length; ++point) {
          std::format_to(std::back_inserter(out.path), "{:.2f} {:.2f} ", data[point].point.x, data[point].point.y);
        }
      }
    }
    g_object_unref(context);
    g_object_unref(map);
    return out;
  }

  // Valid text only: a name from a file or a window may be anything.
  std::string validText(std::string_view text) {
    const Owned<char> valid(g_utf8_make_valid(text.data(), static_cast<gssize>(text.size())));
    return valid.get();
  }

  // An app that is not installed has only its id: the last part of "org.example.Player" is its name.
  std::string_view spokenName(std::string_view name) {
    const auto last = name.rfind('.');
    const bool isId = std::ranges::count(name, '.') >= 2 && name.find(' ') == std::string_view::npos;
    return isId && last + 1 < name.size() ? name.substr(last + 1) : name;
  }

  std::string svgFor(const std::string& letter, const Hue& hue) {
    if (letter.empty()) {
      return {};
    }
    const Outline outline = outlineOf(letter);
    if (outline.path.empty() || outline.width <= 0.0 || outline.height <= 0.0) {
      return {};
    }
    // The room for the letter on the key's top, and how far its corners are rounded outward.
    constexpr double kWidth = 138.0;
    constexpr double kHeight = 126.0;
    constexpr double kCenterX = 128.0;
    constexpr double kCenterY = 112.0;
    constexpr double kRound = 7.0;
    constexpr double kCapital = 71.2; // Outfit's capitals at size 100: a dash or a small sign does not grow past them
    const double scale =
        std::min((kHeight - kRound) / std::max(outline.height, kCapital), (kWidth - kRound) / outline.width);
    const std::string place = std::format(
        "translate({:.2f} {:.2f}) scale({:.4f})", kCenterX - (outline.x + outline.width / 2.0) * scale,
        kCenterY - (outline.y + outline.height / 2.0) * scale, scale
    );
    return std::format(
        kSvg, hue.light, hue.middle, hue.deep, hue.shadow, outline.path, place,
        std::format("{:.2f}", kRound / scale), std::format("{:.2f}", std::max(0.0, kRound - 5.0) / scale)
    );
  }

} // namespace

std::string letter_icon::letterOf(std::string_view name) {
  const std::string text = validText(spokenName(name));
  const char* at = text.c_str();
  while (*at != '\0' && !g_unichar_isalnum(g_utf8_get_char(at))) {
    at = g_utf8_next_char(at);
  }
  if (*at == '\0') {
    return {};
  }
  std::array<char, 6> bytes{};
  const auto put = [&](std::string& out, gunichar c) {
    out.append(bytes.data(), static_cast<std::size_t>(g_unichar_to_utf8(c, bytes.data())));
  };
  std::string out;
  put(out, g_unichar_toupper(g_utf8_get_char(at)));
  // Marks stay with their letter, and a virama joins the next consonant to it ("क्षि").
  constexpr int kVirama = 9; // its canonical combining class
  bool joins = false;
  for (at = g_utf8_next_char(at); *at != '\0'; at = g_utf8_next_char(at)) {
    const gunichar c = g_utf8_get_char(at);
    if (!g_unichar_ismark(c) && !(joins && g_unichar_isalpha(c))) {
      break;
    }
    joins = g_unichar_combining_class(c) == kVirama;
    put(out, c);
  }
  return out;
}

std::size_t letter_icon::colorOf(std::string_view name) {
  const std::string text = validText(spokenName(name));
  const Owned<char> lower(g_utf8_strdown(text.c_str(), -1));
  // CRC-32: the same on every machine and in every version, unlike std::hash.
  std::uint32_t crc = ~0U;
  for (const char* c = lower.get(); *c != '\0'; ++c) {
    crc ^= static_cast<unsigned char>(*c);
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1U) ^ ((crc & 1U) != 0U ? 0xEDB88320U : 0U);
    }
  }
  return ~crc % kHues.size();
}

std::string letter_icon::svg(std::string_view name) { return svgFor(letterOf(name), kHues.at(colorOf(name))); }

std::string letter_icon::source(std::string_view name) {
  const std::string letter = letterOf(name);
  if (letter.empty()) {
    return {};
  }
  const std::size_t color = colorOf(name);
  // One per letter and color, also for a letter that no font can draw. Files looks icons up on a worker too.
  static std::mutex mutex;
  static BoundedCache<std::string, std::string> sources{
      "icons.letters", {.entries = 256}, [](const std::string& source) { return source.capacity(); }
  };
  const std::scoped_lock lock(mutex);
  const std::string key = letter + static_cast<char>('0' + color);
  if (const std::string* known = sources.find(key)) {
    return *known;
  }
  std::string source = svgFor(letter, kHues.at(color));
  if (!source.empty()) {
    const Owned<char> encoded(g_base64_encode(reinterpret_cast<const guchar*>(source.data()), source.size()));
    source = std::string("data:image/svg+xml;base64,") + encoded.get();
  }
  return sources.put(key, std::move(source));
}
