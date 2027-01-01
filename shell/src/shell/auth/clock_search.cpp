#include "shell/auth/clock_search.h"

#include "core/files/wallpaper_library.h"
#include "render/core/renderer.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/clock_style.h"
#include "shell/auth/clock_view.h"
#include "shell/auth/flip_clock.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace {
  // Letters are drawn once at this size.
  constexpr float kUnit = 160.0F;

  using CutJob = std::function<ClockCut()>;

  bool isDigit(char c) { return c >= '0' && c <= '9'; }

  // A line of the time with its digits as "0" to "9", whichever digits it is written with.
  std::string latinLine(std::string_view line) {
    std::string out;
    for (std::size_t i = 0; i < line.size(); ++i) {
      // U+0966..U+096F.
      if (i + 2 < line.size() && line[i] == '\xE0' && line[i + 1] == '\xA5' && line[i + 2] >= '\xA6'
          && line[i + 2] <= '\xAF') {
        out += static_cast<char>('0' + (line[i + 2] - '\xA6'));
        i += 2;
      } else {
        out += line[i];
      }
    }
    return out;
  }

  // The digits that can come at `at` in a line of the time: hours to 23, minutes and seconds to 59.
  std::uint16_t digitsAt(const std::string& line, std::size_t at, bool hours, bool h24) {
    const bool first = (at == 0 || !isDigit(line[at - 1])) && at + 1 < line.size() && isDigit(line[at + 1]);
    if (!first) {
      return 0b11'1111'1111;
    }
    const bool hour = hours && at == 0;
    return hour ? (h24 ? 0b111 : 0b10) : 0b11'1111;
  }

  bool drawsDigits(const ClockState& state) {
    return state.analogHour < 0 && !state.flip && state.wordGridLit.empty() && !state.clockLines.empty()
        && std::ranges::all_of(state.clockLines, [](const std::string& line) {
             return std::ranges::all_of(latinLine(line), [](char c) { return isDigit(c) || c == ':'; });
           });
  }

  TextFont fontOf(const ClockState& state) {
    return {
        .weight = static_cast<FontWeight>(state.clockWeight),
        .family = state.clockFamily,
        .features = "tnum",
        .tracking = state.clockTracking,
        .variations = state.clockVariations,
    };
  }

  // A clock of another kind takes its whole block.
  ClockCut wholeBlock(Renderer& renderer, const ClockState& state) {
    const auto lines = static_cast<float>(std::max<std::size_t>(1, state.clockLines.size()));
    ClockCut cut{.weight = state.clockWeight, .variations = state.clockVariations, .width = lines, .height = lines};
    cut.inkBottom = lines;
    if (state.analogHour >= 0) {
      return cut;
    }
    if (state.flip) {
      cut.width = FlipClock::widthFor(kUnit) / kUnit;
      return cut;
    }
    TextFont font = fontOf(state);
    if (!state.wordGridLit.empty()) {
      // As ClockView lays the grid out: 10 rows, letters 0.62 of a row, spaced by 0.6.
      font.tracking = 0.6F;
      const float row = lines / static_cast<float>(clockWordGrid().size());
      cut.width = renderer.measureText(clockWordGrid().front(), kUnit, font).width / kUnit * 0.62F * row;
      return cut;
    }
    cut.width = 0.0F;
    for (const std::string& line : state.clockLines) {
      cut.width = std::max(cut.width, renderer.measureText(line, kUnit, font).width / kUnit);
    }
    return cut;
  }

  CutJob cutOf(Renderer& renderer, const ClockState& state, bool h24) {
    if (!drawsDigits(state)) {
      return [cut = wholeBlock(renderer, state)] { return cut; };
    }
    const TextFont font = fontOf(state);
    const bool devanagari = std::ranges::any_of(state.clockLines, [](const std::string& line) {
      return line != latinLine(line);
    });
    const auto written = [devanagari](std::string_view text) {
      return devanagari ? devanagariDigits(text) : std::string(text);
    };
    ClockCut cut{
        .weight = state.clockWeight,
        .variations = state.clockVariations,
        .unit = kUnit,
        .stretch = std::max(1.0F, state.clockStretch),
    };
    // A label places its baseline in the line as ClockView's do.
    Label label;
    label.setFontFamily(font.family);
    label.setFontWeight(font.weight);
    label.setFontFeatures(font.features);
    label.setTracking(font.tracking);
    label.setVariations(font.variations);
    label.setFontSize(kUnit);
    label.setLineHeight(kUnit);
    label.setText(written("0"));
    label.measure(renderer);
    const TextMetrics digits = renderer.measureText(written("0123456789"), kUnit, font);
    const std::size_t rows = state.clockLines.size();
    // A stretched line fills a block of two (clockLines): its letters are drawn half the block high, over stretch.
    const bool tall = cut.stretch > 1.0F && rows == 2 && state.clockLines[1].empty();
    const float box = tall ? 2.0F : 1.0F;
    const float shrink = box / cut.stretch;
    const float baseline = (kUnit - label.height()) * 0.5F / kUnit + label.baselineOffset() / kUnit;
    const auto lineBaseline = [&](std::size_t row) {
      return static_cast<float>(row) + box * 0.5F + (baseline - 0.5F) * box;
    };
    cut.unit = kUnit / shrink;
    cut.height = static_cast<float>(rows);
    for (std::size_t row = 0; row < rows; ++row) {
      std::string text = latinLine(state.clockLines[row]);
      if (text.empty()) {
        continue;
      }
      // An hour of one digit leaves room for the hours of two.
      if (row == 0 && (text.size() == 1 || text[1] == ':')) {
        text.insert(text.begin(), '1');
      }
      std::ranges::replace_if(text, isDigit, '0');
      ClockCut::Line line{
          .width = renderer.measureText(written(text), kUnit, font).width / kUnit * shrink,
          .baseline = lineBaseline(row),
      };
      for (std::size_t at = 0; at < text.size(); ++at) {
        const float x = at == 0 ? 0.0F : renderer.measureText(written(text.substr(0, at)), kUnit, font).width / kUnit * shrink;
        line.slots.push_back(
            {.x = x, .digits = isDigit(text[at]) ? digitsAt(text, at, row == 0, h24) : std::uint16_t{0}}
        );
      }
      cut.width = std::max(cut.width, line.width);
      cut.lines.push_back(std::move(line));
    }
    cut.inkTop = cut.lines.front().baseline + digits.inkTop / kUnit * box;
    cut.inkBottom = cut.lines.back().baseline + digits.inkBottom / kUnit * box;
    std::array<std::function<TextAlphaRaster()>, 11> letters;
    for (std::size_t i = 0; i < letters.size(); ++i) {
      letters[i] = renderer.deferTextAlpha(i < 10 ? written(std::string(1, static_cast<char>('0' + i))) : ":", kUnit, font);
    }
    return [cut = std::move(cut), letters = std::move(letters)] {
      ClockCut drawn = cut;
      for (std::size_t i = 0; i < letters.size(); ++i) {
        drawn.glyphs[i] = letters[i] ? letters[i]() : TextAlphaRaster{};
      }
      return drawn;
    };
  }

  SpotScene sceneOf(const DepthMask* mask, const ClockWant& want) {
    if (mask != nullptr) {
      const int columns = std::max(1, static_cast<int>(std::lround(want.sw / want.sh * kSpotRows)));
      const DepthSample sample = sampleDepth(
          *mask, want.backdrop.view,
          {.x = want.backdrop.originX,
           .y = want.backdrop.originY,
           .width = static_cast<int>(want.sw),
           .height = static_cast<int>(want.sh),
           .pixelWidth = columns,
           .pixelHeight = kSpotRows},
          0
      );
      SpotScene scene{.columns = sample.width, .rows = sample.height, .front = sample.mask};
      for (std::size_t at = 0; at < sample.mask.size(); ++at) {
        const std::size_t pixel = at * 3U;
        scene.luma.push_back(static_cast<std::uint8_t>(
            (sample.rgb[pixel] * 54U + sample.rgb[pixel + 1U] * 183U + sample.rgb[pixel + 2U] * 19U) / 256U
        ));
        scene.front[at] = sample.inside[at] != 0 ? sample.mask[at] : std::uint8_t{0};
      }
      if (!scene.empty()) {
        return scene;
      }
    }
    // Nothing is known of the picture: even ground.
    static const LumaGrid kEven{.columns = 1, .rows = 1, .cells = {128}};
    return spotScene(want.luma.empty() ? kEven : want.luma, want.sw, want.sh);
  }

  // As the clock's glass will be cut and judged there (ClockFront).
  bool readsBehind(const DepthMask& mask, const ClockWant& want, std::span<const GlassCoverage> every) {
    DepthBox box = depthBox(every.front());
    box.x += want.backdrop.originX;
    box.y += want.backdrop.originY;
    const auto front = cropDepthFront(mask, want.backdrop.view, box);
    return !front.empty() && depthReadable(mask, want.backdrop.view, box, every, front);
  }
} // namespace

ClockSpot placeClock(const DepthMask* mask, const ClockWant& want, const ClockSearch& search) {
  return search.run(sceneOf(mask, want), [&](std::span<const GlassCoverage> every) {
    return mask != nullptr && readsBehind(*mask, want, every);
  });
}

ClockSearch clockSearch(
    Renderer& renderer, const ClockState& state, const AuthClockOptions& options, const ClockWant& want
) {
  ClockSearch search;
  std::vector<CutJob> cuts;
  const auto add = [&](const ClockState& as) {
    cuts.push_back(cutOf(renderer, as, options.h24));
    search.looks.push_back({.weight = as.clockWeight, .variations = as.clockVariations});
  };
  add(state);
  // Where the user put it, it has the look that they gave it.
  if (!want.at) {
    for (const ClockWidth& width : clockWidths(clockStyleById(options.style), options.axes)) {
      ClockState as = state;
      as.clockWeight = width.weight;
      as.clockVariations = std::string(width.variations);
      add(as);
    }
  }
  const float s = std::max(0.1F, want.scale);
  const AuthClockBand band = pictureClockBand(want.sh, s, want.reasonCard);
  const TextFont dateFont{.weight = FontWeight::SemiBold};
  ClockSpotInput input{
      .sw = want.sw,
      .sh = want.sh,
      // Ink takes a front too, but not one that moves.
      .behind = want.depth && (state.clockGlass || (state.inkIsDigits() && !wallpaper_library::isArt(want.backdrop.wallpaper))),
      .size = want.size,
      .at = want.at ? std::optional(std::pair{
                          static_cast<float>(want.at->x) * 0.001F * want.sw, static_cast<float>(want.at->y) * 0.001F * want.sh
                      })
                    : std::nullopt,
      .top = band.top,
      .bottom = band.bottom,
      .dateWidth =
          state.date.empty() ? 0.0F : renderer.measureText(state.date, Tokens::typeTitle2.size * s, dateFont).width,
      .dateHeight = Tokens::typeTitle2.line * s,
      .dateGap = Tokens::spaceP12 * s,
  };
  search.run = [input = std::move(input), cuts = std::move(cuts)](const SpotScene& scene, ClockSearch::Reads reads) {
    ClockSpotInput drawn = input;
    drawn.reads = std::move(reads);
    for (const CutJob& cut : cuts) {
      drawn.cuts.push_back(cut());
    }
    return clockSpot(scene, drawn);
  };
  return search;
}
