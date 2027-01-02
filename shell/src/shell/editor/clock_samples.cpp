#include "shell/editor/clock_samples.h"

#include "design_tokens.h"
#include "i18n/i18n.h"
#include "render/core/color.h"
#include "shell/auth/auth_clock.h"
#include "tokens/desktop_clock.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <format>
#include <glib.h>
#include <ranges>

namespace editor {
  namespace {

    // The height of a clock font's digits as a share of its size: the desktop's clock counts the digits, the lock
    // screen's the font.
    constexpr float kDigitShare = 0.72F;

    constexpr ClockAxisValues axes(int weight, int width, int round) {
      return {.weight = weight, .width = width, .round = round, .slant = 0};
    }

    // The card shows the first eight; the last is known for the desktop's clock.
    constexpr std::size_t kShownFonts = 8;
    constexpr std::array<CardFont, 9> kCardFonts{{
        {.name = "bold", .style = "flex", .axes = axes(760, 100, 0), .face = "bold"},
        {.name = "light", .style = "flex", .axes = axes(330, 88, 0), .face = "light"},
        {.name = "soft", .style = "flex", .axes = axes(980, 112, 100), .face = "soft"},
        {.name = "slim", .style = "flex", .axes = axes(560, 30, 0), .face = "slim"},
        {.name = "serif", .style = "editorial", .axes = {}, .face = "serif"},
        {.name = "italic", .style = "italic", .axes = {}, .face = "italic"},
        {.name = "poster", .style = "poster", .axes = {}, .face = "poster"},
        {.name = "devanagari", .style = "devanagari", .axes = {}, .face = "devanagari"},
        {.name = "grotesk", .style = "outline", .axes = {}, .face = "grotesk"},
    }};

    std::optional<int> numberOf(std::string_view text) {
      int value = 0;
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
      return error == std::errc{} && end == text.data() + text.size() ? std::optional(value) : std::nullopt;
    }

    bool isColour(std::string_view text) {
      constexpr std::array<std::string_view, 4> kNames{"white", "accent", "wallpaper", "gradient"};
      Color colour;
      return std::ranges::contains(kNames, text) || (text.starts_with('#') && tryParseHexColor(text, colour));
    }

    bool isMaterial(std::string_view text) { return text == "glass" || text == "tint" || text == "solid"; }

    bool isSize(std::string_view text) {
      return text.empty() || clockFillsSpace(text) || clockSizeFor(text) > 0.0F;
    }

    desktop_clock::Material materialOf(std::string_view text) {
      return text == "solid" ? desktop_clock::Material::Solid
          : text == "tint"   ? desktop_clock::Material::Tint
                             : desktop_clock::Material::Glass;
    }

  } // namespace

  std::span<const CardFont> lockCardFonts() noexcept { return std::span(kCardFonts).first(kShownFonts); }

  int cardFontOf(std::string_view style, const ClockAxisValues& values) noexcept {
    int nearest = -1;
    int far = 0;
    for (std::size_t i = 0; i < kCardFonts.size(); ++i) {
      const CardFont& font = kCardFonts[i];
      if (font.style != style) {
        continue;
      }
      // One font with several of these names: the nearest in weight and width.
      const int away =
          std::abs(font.axes.weight - values.weight) + 4 * std::abs(font.axes.width - values.width);
      if (nearest < 0 || away < far) {
        nearest = static_cast<int>(i);
        far = away;
      }
    }
    return nearest;
  }

  std::string styleName(const ClockStyle& style) {
    return i18n::tr("settings.schema.lockscreen.clock-style." + std::string(style.id));
  }

  ClockSample sampleOf(const ClockStyle& style, const ClockAxisValues& values) {
    ClockSample sample{
        .family = clockFontFamily(style),
        .weight = clockWeightFor(style, values, 30),
        .variations = clockVariationsFor(style, values),
        .tracking = style.tracking,
        .stroke = style.stroke,
    };
    switch (style.layout) {
    case ClockLayout::Line:
    case ClockLayout::Poster:
      sample.lines = {std::string(kSampleTime)};
      break;
    case ClockLayout::Stacked:
      sample.lines = {std::string(kSampleTime.substr(0, 2)), std::string(kSampleTime.substr(3))};
      break;
    case ClockLayout::Words:
      sample.lines = {"ten", "oh nine"};
      break;
    case ClockLayout::Analog:
      sample.glyph = "clock";
      break;
    case ClockLayout::Orbit:
      sample.glyph = "planet";
      break;
    case ClockLayout::Flip:
      sample.glyph = "columns-2";
      break;
    case ClockLayout::WordGrid:
      sample.glyph = "grid-dots";
      break;
    }
    if (style.devanagari) {
      std::ranges::transform(sample.lines, sample.lines.begin(), devanagariDigits);
    }
    return sample;
  }

  ClockSample sampleOf(const desktop_clock::Face& face) {
    std::string variations;
    if (face.widthMax > 0) {
      variations = std::format("wdth={}", face.width);
    }
    if (!face.axes.empty()) {
      variations += std::format("{}{}", variations.empty() ? "" : ",", face.axes);
    }
    return {
        .lines = {face.devanagari ? "१०:०९" : std::string(kSampleTime)},
        .family = lockFontFamily(face.file, face.family),
        .weight = face.weight,
        .variations = std::move(variations),
        .tracking = -0.005F,
    };
  }

  ClockSample sampleOf(const desktop_clock::Face& face, std::string_view text) {
    // Longer ones would be too small to tell the fonts apart.
    constexpr glong kLetters = 6;
    ClockSample sample = sampleOf(face);
    const std::size_t from = std::min(text.find_first_not_of(" \n"), text.size());
    std::string word(text.substr(from, text.find_first_of(" \n", from) - from));
    if (face.devanagari) {
      // A Devanagari letter is one with its signs, which must not be cut off it.
      word = word.size() <= 24 ? word : std::string{};
    } else if (g_utf8_strlen(word.c_str(), -1) > kLetters) {
      word.resize(static_cast<std::size_t>(g_utf8_offset_to_pointer(word.c_str(), kLetters) - word.c_str()));
    }
    sample.lines = {word.empty() ? std::string(face.devanagari ? "नमस्ते" : "Hello") : std::move(word)};
    sample.tracking = 0.0F;
    return sample;
  }

  std::span<const Look> looks() {
    static const std::array<Look, 6> kLooks{{
        {.name = "summit", .clock = {.style = "flex", .axes = axes(640, 100, 100), .material = "glass", .size = "300"}},
        {.name = "quiet", .clock = {.style = "flex", .axes = axes(330, 88, 0), .material = "solid", .size = "104"},
         .colour = 1},
        {.name = "tall", .clock = {.style = "flex", .axes = axes(560, 30, 0), .material = "glass", .size = "400"}},
        {.name = "cover", .clock = {.style = "poster", .material = "tint", .size = "132"}, .colour = 1},
        {.name = "soft", .clock = {.style = "flex", .axes = axes(980, 112, 100), .material = "tint", .size = "210"},
         .colour = 3},
        {.name = "letter", .clock = {.style = "italic", .material = "solid", .size = "230"}, .colour = 2},
    }};
    return kLooks;
  }

  std::string colourText(const Color& colour) {
    std::string text = formatRgbHex(colour);
    return StringUtils::toLower(text);
  }

  ClockLook lookFor(const Look& look, const PictureColours& colours) {
    ClockLook clock = look.clock;
    clock.colour = look.colour == 0 ? "white" : colourText(colours[std::min(look.colour, colours.size() - 1)]);
    return clock;
  }

  Color inkOf(std::string_view colour, Color accent, Color wallpaper) {
    Color ink{1.0F, 1.0F, 1.0F, 1.0F};
    if (colour == "accent") {
      return accent;
    }
    if (colour == "wallpaper" || colour == "gradient") {
      return wallpaper;
    }
    if (colour.starts_with('#')) {
      (void)tryParseHexColor(colour, ink);
      ink.a = 1.0F;
    }
    return ink;
  }

  LookTile lookTile(std::string name, const ClockLook& look, Color accent, Color inkFrom, Color inkTo) {
    const Color ink = inkOf(look.colour, accent, inkFrom);
    const float size = std::max(clockSizeFor(look.size), 0.0F);
    // As on a screen 1080 high, a little larger so that it reads in the tile.
    const float part = std::clamp((size > 0.0F ? size : 170.0F) / 1080.0F * 1.9F, 0.16F, 0.5F);
    return {
        .name = std::move(name),
        .clock = sampleOf(clockStyleById(look.style), look.axes),
        .ink = {.name = {}, .from = ink, .to = look.colour == "gradient" ? inkTo : ink},
        .size = part,
        .opacity = look.material == "solid" ? 1.0F : look.material == "tint" ? 0.7F : 0.82F,
        .top = std::max(0.2F, 0.46F - part * 0.5F),
    };
  }

  ClockLook lookOf(const LockscreenConfig& lock) {
    return {
        .style = lock.clockStyle,
        .axes = {.weight = lock.clockWeight, .width = lock.clockWidth, .round = lock.clockRound, .slant = lock.clockSlant},
        .material = lock.clockMaterial,
        .frost = lock.clockFrost,
        .colour = lock.clockColor,
        .size = lock.clockSize,
    };
  }

  void apply(const ClockLook& look, LockscreenConfig& lock) {
    lock.clockStyle = look.style;
    lock.clockWeight = look.axes.weight;
    lock.clockWidth = look.axes.width;
    lock.clockRound = look.axes.round;
    lock.clockSlant = look.axes.slant;
    lock.clockMaterial = look.material;
    lock.clockFrost = look.frost;
    lock.clockColor = look.colour;
    lock.clockSize = look.size;
  }

  ClockLook lookOf(const desktop_clock::Settings& clock) {
    const desktop_clock::Face& face = desktop_clock::faceById(clock.face);
    const auto card = std::ranges::find(kCardFonts, std::string_view(face.id), &CardFont::face);
    ClockLook look{
        .frost = clock.frost,
        .colour = clock.colour.empty() ? "white" : clock.colour,
        .size = std::to_string(static_cast<int>(std::lround(clock.size / kDigitShare))),
    };
    look.material = clock.material == desktop_clock::Material::Solid ? "solid"
        : clock.material == desktop_clock::Material::Tint            ? "tint"
                                                                     : "glass";
    if (card != kCardFonts.end()) {
      look.style = card->style;
      look.axes = card->axes;
    }
    if (look.style == "flex") {
      look.axes.weight = clock.weight > 0 ? clock.weight : face.weight;
      look.axes.width = clock.width > 0 ? clock.width : face.width;
    }
    return look;
  }

  desktop_clock::SettingsMap settingsOf(const ClockLook& look, desktop_clock::SettingsMap settings) {
    const int card = cardFontOf(look.style, look.axes);
    const desktop_clock::Face& face =
        desktop_clock::faceById(card >= 0 ? kCardFonts[static_cast<std::size_t>(card)].face : std::string_view("light"));
    settings.insert_or_assign("face", std::string(face.id));
    settings.erase("weight");
    settings.erase("width");
    if (look.style == "flex" && look.axes.weight > 0) {
      settings.insert_or_assign("weight", static_cast<std::int64_t>(look.axes.weight));
      if (look.axes.width > 0) {
        settings.insert_or_assign("width", static_cast<std::int64_t>(look.axes.width));
      }
    }
    settings.insert_or_assign("material", std::string(look.material));
    settings.insert_or_assign("frost", static_cast<std::int64_t>(look.frost));
    if (look.colour.starts_with('#')) {
      settings.insert_or_assign("colour", look.colour);
    } else {
      settings.erase("colour");
    }
    if (const float size = clockSizeFor(look.size); size > 0.0F) {
      settings.insert_or_assign(
          "size",
          static_cast<double>(std::clamp(
              size * kDigitShare, Tokens::componentDesktopClockSizeMin, Tokens::componentDesktopClockSizeMax
          ))
      );
    }
    return settings;
  }

  std::string keptText(const ClockLook& look) {
    return std::format(
        "{};{};{};{};{};{};{};{};{}", look.style, look.axes.weight, look.axes.width, look.axes.round, look.axes.slant,
        look.material, look.frost, look.colour, look.size
    );
  }

  std::optional<ClockLook> keptLook(std::string_view text) {
    std::vector<std::string_view> parts;
    for (const auto part : std::views::split(text, ';')) {
      parts.emplace_back(part.begin(), part.end());
    }
    if (parts.size() != 9) {
      return std::nullopt;
    }
    const std::array numbers{
        numberOf(parts[1]), numberOf(parts[2]), numberOf(parts[3]), numberOf(parts[4]), numberOf(parts[6])
    };
    if (!std::ranges::all_of(numbers, [](const auto& number) { return number.has_value(); })
        || clockStyleById(parts[0]).id != parts[0]
        || !isMaterial(parts[5])
        || !isColour(parts[7])
        || !isSize(parts[8])) {
      return std::nullopt;
    }
    return ClockLook{
        .style = std::string(parts[0]),
        .axes = {
            .weight = std::clamp(*numbers[0], 0, 1000), .width = std::clamp(*numbers[1], 0, 200),
            .round = std::clamp(*numbers[2], -1, 100), .slant = std::clamp(*numbers[3], 0, 15)
        },
        .material = std::string(parts[5]),
        .frost = std::clamp(*numbers[4], 0, 100),
        .colour = std::string(parts[7]),
        .size = std::string(parts[8]),
    };
  }

} // namespace editor
