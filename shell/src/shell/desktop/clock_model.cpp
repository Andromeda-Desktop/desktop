#include "shell/desktop/clock_model.h"

#include "render/core/color.h"
#include "shell/auth/auth_clock.h"
#include "time/time_format.h"
#include "tokens/desktop_clock.h"

#include <algorithm>
#include <array>
#include <format>
#include <vector>

namespace desktop_clock {
  namespace {

    constexpr std::string_view kFlex = "ClockFlex-Variable.ttf";
    constexpr std::string_view kFlexFamily = "Andromeda Clock Flex";

    constexpr std::array<StrokeShare, 8> kFlexStrokes{{
        {100, .0247F},
        {200, .048F},
        {300, .071F},
        {400, .094F},
        {500, .126F},
        {600, .155F},
        {800, .215F},
        {1000, .274F},
    }};
    // The serif's hairlines are the same at every weight and width.
    constexpr std::array<StrokeShare, 1> kSerifStrokes{{{400, .0136F}}};
    constexpr std::array<StrokeShare, 4> kGroteskStrokes{{{300, .077F}, {400, .099F}, {500, .128F}, {700, .155F}}};
    constexpr std::array<StrokeShare, 8> kDevanagariStrokes{{
        {100, .0488F},
        {200, .066F},
        {300, .0907F},
        {400, .133F},
        {500, .155F},
        {600, .181F},
        {800, .232F},
        {900, .258F},
    }};

    constexpr Face flex(std::string_view id, int weight, int width, std::string_view axes) {
      return {
          .id = id,
          .file = kFlex,
          .family = kFlexFamily,
          .weight = weight,
          .weightMin = 1,
          .weightMax = 1000,
          .width = width,
          .widthMin = 25,
          .widthMax = 151,
          .axes = axes,
          .strokes = kFlexStrokes,
      };
    }

    constexpr std::array<Face, 7> kFaces{
        flex("light", 330, 88, "ROND=0,opsz=144"),
        flex("bold", 760, 100, "ROND=0,opsz=144"),
        flex("soft", 980, 112, "ROND=100,opsz=144"),
        flex("slim", 560, 30, "ROND=0,opsz=144"),
        Face{
            .id = "serif",
            .file = "ClockSerif-Variable.ttf",
            .family = "Andromeda Clock Serif",
            .weight = 400,
            .width = 100,
            .widthMin = 62,
            .widthMax = 100,
            .strokes = kSerifStrokes,
        },
        Face{
            .id = "grotesk",
            .file = "SpaceGrotesk-Variable.ttf",
            .family = "Space Grotesk",
            .weight = 500,
            .weightMin = 300,
            .weightMax = 700,
            .strokes = kGroteskStrokes,
        },
        Face{
            .id = "devanagari",
            .file = "ClockDevanagari-Variable.ttf",
            .family = "Andromeda Clock Devanagari",
            .weight = 300,
            .width = 100,
            .widthMin = 62,
            .widthMax = 100,
            .devanagari = true,
            .strokes = kDevanagariStrokes,
        },
    };

    template <typename T> T setting(const SettingsMap& settings, const std::string& key, T fallback) {
      const auto it = settings.find(key);
      if (it == settings.end()) {
        return fallback;
      }
      return andromeda::config::widgetSettingValueAs<T>(it->second).value_or(std::move(fallback));
    }

    std::string devanagariDigits(std::string_view text) {
      std::string out;
      for (const char c : text) {
        if (c >= '0' && c <= '9') {
          // U+0966..U+096F.
          out += {'\xE0', '\xA5', static_cast<char>(0xA6 + (c - '0'))};
        } else {
          out += c;
        }
      }
      return out;
    }

    std::int64_t unixSeconds(std::chrono::system_clock::time_point time) {
      return std::chrono::floor<std::chrono::seconds>(time.time_since_epoch()).count();
    }

    std::string timeText(const Settings& settings, std::chrono::system_clock::time_point now, bool hour24) {
      const std::string_view format = !settings.format.empty() ? std::string_view(settings.format)
          : hour24                                             ? "%H:%M"
                                                               : "%-I:%M";
      const std::string text = formatTimezoneUnixTime(unixSeconds(now), format, settings.timezone);
      return faceById(settings.face).devanagari ? devanagariDigits(text) : text;
    }

    std::string dateText(const Settings& settings, std::chrono::system_clock::time_point now) {
      return formatTimezoneUnixTime(unixSeconds(now), "%A %-d %B", settings.timezone);
    }

    // One entry per line: the format's own lines, and stacked the hours over the minutes.
    std::vector<std::string> linesOf(const std::string& time, bool stacked) {
      std::vector<std::string> lines;
      std::size_t from = 0;
      while (from <= time.size()) {
        const std::size_t end = std::min(time.find('\n', from), time.size());
        lines.push_back(time.substr(from, end - from));
        from = end + 1;
      }
      if (stacked && lines.size() == 1) {
        if (const std::size_t colon = lines.front().find(':'); colon != std::string::npos) {
          lines = {lines.front().substr(0, colon), lines.front().substr(colon + 1)};
        }
      }
      return lines;
    }

  } // namespace

  std::span<const Face> faces() noexcept { return kFaces; }

  const Face& faceById(std::string_view id) noexcept {
    const auto* face = std::ranges::find(kFaces, id, &Face::id);
    return face != kFaces.end() ? *face : kFaces.front();
  }

  bool drawsClock(const SettingsMap& settings) noexcept {
    const auto it = settings.find("clock_style");
    if (it == settings.end()) {
      return true;
    }
    const auto* style = std::get_if<std::string>(&it->second);
    return style == nullptr || (*style != "analog" && *style != "word-grid");
  }

  float sizeFromBox(float width, float height, float uiScale) noexcept {
    // The old digital clock drew one line of 4 x the body size and scaled it into its box: the digits' cap height
    // is about 0.6 of the box's height and 0.25 of its width.
    if (width <= 0.0F || height <= 0.0F) {
      return Tokens::componentDesktopClockSizeMin;
    }
    return std::clamp(
        std::min(height * 0.6F, width * 0.25F) / std::max(0.1F, uiScale), Tokens::componentDesktopClockSizeMin,
        Tokens::componentDesktopClockSizeMax
    );
  }

  andromeda::config::schema::WidgetSettingSchema settingSchema() {
    using andromeda::config::schema::WidgetSettingType;
    std::vector<std::string> faceIds;
    for (const Face& face : faces()) {
      faceIds.emplace_back(face.id);
    }
    return {
        {.key = "face", .type = WidgetSettingType::Enum, .enumValues = std::move(faceIds)},
        {.key = "weight", .type = WidgetSettingType::Int, .minValue = 0.0, .maxValue = 1000.0},
        {.key = "width", .type = WidgetSettingType::Int, .minValue = 0.0, .maxValue = 1000.0},
        {.key = "size",
         .type = WidgetSettingType::Double,
         .minValue = static_cast<double>(Tokens::componentDesktopClockSizeMin),
         .maxValue = static_cast<double>(Tokens::componentDesktopClockSizeMax)},
        {.key = "material", .type = WidgetSettingType::Enum, .enumValues = {"glass", "solid", "tint"}},
        {.key = "frost", .type = WidgetSettingType::Int, .minValue = 0.0, .maxValue = 100.0},
        {.key = "colour", .type = WidgetSettingType::String},
        {.key = "stacked", .type = WidgetSettingType::Bool},
        {.key = "behind", .type = WidgetSettingType::Bool},
        {.key = "date", .type = WidgetSettingType::Bool},
    };
  }

  Settings settingsFrom(const SettingsMap& settings) {
    Settings out;
    out.face = faceById(setting<std::string>(settings, "face", out.face)).id;
    out.weight = std::max(0, setting<int>(settings, "weight", 0));
    out.width = std::max(0, setting<int>(settings, "width", 0));
    out.size = std::clamp(
        setting<float>(settings, "size", Tokens::componentDesktopClockSize), Tokens::componentDesktopClockSizeMin,
        Tokens::componentDesktopClockSizeMax
    );
    const std::string material = setting<std::string>(settings, "material", "glass");
    out.material = material == "solid" ? Material::Solid : material == "tint" ? Material::Tint : Material::Glass;
    out.frost = std::clamp(setting<int>(settings, "frost", 0), 0, 100);
    out.colour = setting<std::string>(settings, "colour", {});
    out.stacked = setting<bool>(settings, "stacked", false);
    out.behind = setting<bool>(settings, "behind", true);
    out.date = setting<bool>(settings, "date", true);
    // The old default format and a format with seconds, which the desktop does not show, say nothing of their own.
    const std::string format = setting<std::string>(settings, "format", {});
    if (format != "{:%H:%M}" && !formatShowsSeconds(format)) {
      out.format = format;
    }
    out.timezone = setting<std::string>(settings, "timezone", {});
    return out;
  }

  namespace {
    bool hasLetters(std::string_view text) noexcept {
      for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
          return true;
        }
        if (c >= 0x80) {
          // Devanagari digits U+0966..U+096F are the only non-ASCII glyphs bundled in the clock fonts.
          if (c == 0xE0
              && i + 2 < text.size()
              && static_cast<unsigned char>(text[i + 1]) == 0xA5
              && static_cast<unsigned char>(text[i + 2]) >= 0xA6
              && static_cast<unsigned char>(text[i + 2]) <= 0xAF) {
            i += 2;
            continue;
          }
          return true;
        }
      }
      return false;
    }

    int weightOf(const Face& face, const Settings& settings) noexcept {
      return settings.weight > 0 ? std::clamp(settings.weight, face.weightMin, face.weightMax) : face.weight;
    }
  } // namespace

  float thinnestStroke(const Settings& settings) noexcept {
    const Face& face = faceById(settings.face);
    const int weight = weightOf(face, settings);
    StrokeShare below = face.strokes.front();
    for (const StrokeShare& at : face.strokes) {
      if (at.weight >= weight) {
        const float part = at.weight == below.weight
            ? 1.0F
            : static_cast<float>(weight - below.weight) / static_cast<float>(at.weight - below.weight);
        return below.share + (at.share - below.share) * std::clamp(part, 0.0F, 1.0F);
      }
      below = at;
    }
    // Heavier than measured: as the heaviest; lighter than the lightest is taken above.
    return below.share;
  }

  float strokeGrow(const Settings& settings, float height) noexcept {
    constexpr float kThinnest = 5.0F;
    return std::max(0.0F, (kThinnest - thinnestStroke(settings) * height) / 2.0F);
  }

  ClockState stateAt(const Settings& settings, std::chrono::system_clock::time_point now, bool hour24, bool glass) {
    const Face& face = faceById(settings.face);
    ClockState state;
    state.time = timeText(settings, now, hour24);
    state.clockLines = linesOf(state.time, settings.stacked);
    const bool letters = hasLetters(state.time);
    state.clockFamily = letters ? std::string{} : lockFontFamily(face.file, face.family);
    state.clockWeight = letters ? std::clamp(weightOf(face, settings), 100, 900) : weightOf(face, settings);
    state.clockTracking = -0.005F;
    state.clockProportional = true;
    if (!letters) {
      if (face.widthMax > 0) {
        const int width = settings.width > 0 ? std::clamp(settings.width, face.widthMin, face.widthMax) : face.width;
        state.clockVariations = std::format("wdth={}", width);
      }
      if (!face.axes.empty()) {
        state.clockVariations += std::format("{}{}", state.clockVariations.empty() ? "" : ",", face.axes);
      }
    }
    if (Color ink; settings.colour.starts_with('#') && tryParseHexColor(settings.colour, ink)) {
      state.clockInk = packRgba(withAlpha(ink, 1.0F));
    }
    state.clockTint = settings.material == Material::Tint;
    state.clockGlass = glass && settings.material == Material::Glass;
    if (settings.date) {
      state.date = dateText(settings, now);
    }
    return state;
  }

  std::string spokenText(const Settings& settings, std::chrono::system_clock::time_point now, bool hour24) {
    std::string time = timeText(settings, now, hour24);
    std::ranges::replace(time, '\n', ' ');
    return std::format("{}, {}", time, dateText(settings, now));
  }

  std::chrono::milliseconds untilNextMinute(std::chrono::system_clock::time_point now) {
    using namespace std::chrono;
    const auto since = duration_cast<milliseconds>(now.time_since_epoch());
    return duration_cast<milliseconds>(minutes(1)) - (since % duration_cast<milliseconds>(minutes(1)));
  }

} // namespace desktop_clock
