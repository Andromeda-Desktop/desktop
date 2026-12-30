#include "shell/auth/clock_placer.h"

#include "core/blocking_pool.h"
#include "render/core/renderer.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/clock_view.h"
#include "shell/auth/flip_clock.h"
#include "ui/controls/label.h"
#include "ui/style.h"
#include "wallpaper/wallpaper_depth.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <system_error>
#include <utility>

namespace {
  // Letters are drawn once at this size.
  constexpr float kUnit = 160.0F;

  using CutJob = std::function<ClockCut()>;

  bool isDigit(char c) { return c >= '0' && c <= '9'; }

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
             return std::ranges::all_of(line, [](char c) { return isDigit(c) || c == ':'; });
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
    label.setText("0");
    label.measure(renderer);
    const TextMetrics digits = renderer.measureText("0123456789", kUnit, font);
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
      std::string text = state.clockLines[row];
      if (text.empty()) {
        continue;
      }
      // An hour of one digit leaves room for the hours of two.
      if (row == 0 && (text.size() == 1 || text[1] == ':')) {
        text.insert(text.begin(), '1');
      }
      std::ranges::replace_if(text, isDigit, '0');
      ClockCut::Line line{
          .width = renderer.measureText(text, kUnit, font).width / kUnit * shrink,
          .baseline = lineBaseline(row),
      };
      for (std::size_t at = 0; at < text.size(); ++at) {
        const float x = at == 0 ? 0.0F : renderer.measureText(text.substr(0, at), kUnit, font).width / kUnit * shrink;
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
      letters[i] = renderer.deferTextAlpha(i < 10 ? std::string(1, static_cast<char>('0' + i)) : ":", kUnit, font);
    }
    return [cut = std::move(cut), letters = std::move(letters)] {
      ClockCut drawn = cut;
      for (std::size_t i = 0; i < letters.size(); ++i) {
        drawn.glyphs[i] = letters[i] ? letters[i]() : TextAlphaRaster{};
      }
      return drawn;
    };
  }

  // What is looked at: the picture of `mask` with what stands in front in it; null = the brightness alone.
  SpotScene sceneOf(const DepthMask* mask, const ClockPlacer::Want& want) {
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

  // As the clock's glass will be cut and judged there (ClockDepth).
  bool readsBehind(const DepthMask& mask, const ClockPlacer::Want& want, std::span<const GlassCoverage> every) {
    DepthBox box = depthBox(every.front());
    box.x += want.backdrop.originX;
    box.y += want.backdrop.originY;
    const auto front = cropDepthFront(mask, want.backdrop.view, box);
    return !front.empty() && depthFrontReadable(every, front);
  }

  ClockSpot placeIn(const std::filesystem::path& maskDir, const ClockPlacer::Want& want, const ClockPlacer::Search& search) {
    std::optional<DepthMask> mask;
    if (!maskDir.empty() && !want.backdrop.wallpaper.empty()) {
      const auto file = WallpaperDepth::maskFileFor(maskDir, want.backdrop.wallpaper);
      mask = file ? readDepthMask(*file) : std::nullopt;
    }
    return search.run(sceneOf(mask ? &*mask : nullptr, want), [&](std::span<const GlassCoverage> every) {
      return mask && readsBehind(*mask, want, every);
    });
  }

  // The mask that goes with the picture as it is now, and when it was made; empty = no picture to go by.
  std::string maskStamp(const std::filesystem::path& maskDir, const std::string& wallpaper) {
    const auto file = wallpaper.empty() ? std::nullopt : WallpaperDepth::maskFileFor(maskDir, wallpaper);
    if (!file) {
      return {};
    }
    std::error_code ec;
    const auto made = std::filesystem::last_write_time(*file, ec);
    return std::format("{} {}", file->string(), ec ? 0 : made.time_since_epoch().count());
  }
} // namespace

ClockPlacer::Search ClockPlacer::search(
    Renderer& renderer, const ClockState& state, const AuthClockOptions& options, const Want& want
) {
  Search search;
  std::vector<CutJob> cuts;
  const auto add = [&](const ClockState& as) {
    cuts.push_back(cutOf(renderer, as, options.h24));
    search.looks.push_back({.weight = as.clockWeight, .variations = as.clockVariations});
  };
  add(state);
  for (const ClockWidth& width : clockWidths(clockStyleById(options.style), options.axes)) {
    ClockState as = state;
    as.clockWeight = width.weight;
    as.clockVariations = std::string(width.variations);
    add(as);
  }
  const float s = std::max(0.1F, want.scale);
  const AuthClockBand band = pictureClockBand(want.sh, s, want.reasonCard);
  const TextFont dateFont{.weight = FontWeight::SemiBold};
  ClockSpotInput input{
      .sw = want.sw,
      .sh = want.sh,
      // Only the clock's glass takes a front.
      .behind = state.clockGlass,
      .size = want.size,
      .top = band.top,
      .bottom = band.bottom,
      .dateWidth =
          state.date.empty() ? 0.0F : renderer.measureText(state.date, Tokens::typeTitle2.size * s, dateFont).width,
      .dateHeight = Tokens::typeTitle2.line * s,
      .dateGap = Tokens::spaceP12 * s,
  };
  search.run = [input = std::move(input), cuts = std::move(cuts)](const SpotScene& scene, Search::Reads reads) {
    ClockSpotInput drawn = input;
    drawn.reads = std::move(reads);
    for (const CutJob& cut : cuts) {
      drawn.cuts.push_back(cut());
    }
    return clockSpot(scene, drawn);
  };
  return search;
}

std::vector<ClockPlacer::Known> ClockPlacer::s_known;

std::optional<ClockSpot>
ClockPlacer::spot(Renderer& renderer, ClockState& state, const AuthClockOptions& options, const Want& want) {
  Key key{
      .backdrop = want.backdrop,
      .look = std::format(
          "{} {} {} {} {} {} {} {}", options.style, state.clockGlass, options.h24, options.seconds, options.axes.weight,
          options.axes.width, options.axes.round, options.axes.slant
      ),
      .date = state.date,
      .sw = want.sw,
      .sh = want.sh,
      .scale = want.scale,
      .size = want.size,
      .reasonCard = want.reasonCard,
      .luma = !want.luma.empty(),
  };
  if (want.sw > 0.0F && want.sh > 0.0F && (m_key != key || m_stale)) {
    m_stale = false;
    m_key = std::move(key);
    ++m_generation;
    Known known{.key = *m_key, .mask = maskStamp(m_maskDir, want.backdrop.wallpaper)};
    const auto at = std::ranges::find_if(s_known, [&](const Known& one) {
      return !one.mask.empty() && one.mask == known.mask && one.key == known.key;
    });
    if (at != s_known.end()) {
      m_spot = at->spot;
      m_looks = at->looks;
    } else {
      Search found = search(renderer, state, options, want);
      BlockingPool::instance().run<ClockSpot>(
          m_alive, [dir = m_maskDir, want, found] { return placeIn(dir, want, found); },
          [this, generation = m_generation, known = std::move(known), looks = found.looks](ClockSpot spot) mutable {
            // A later search is on its way.
            if (generation != m_generation) {
              return;
            }
            m_looks = std::move(looks);
            m_spot = spot;
            if (!known.mask.empty()) {
              std::erase_if(s_known, [&](const Known& one) { return one.key == known.key; });
              if (s_known.size() == kKnown) {
                s_known.erase(s_known.begin());
              }
              known.spot = spot;
              known.looks = m_looks;
              s_known.push_back(std::move(known));
            }
            if (m_ready) {
              m_ready();
            }
          }
      );
    }
  }
  if (m_spot && m_spot->cut > 0 && m_spot->cut < m_looks.size()) {
    state.clockWeight = m_looks[m_spot->cut].weight;
    state.clockVariations = m_looks[m_spot->cut].variations;
  }
  return m_spot;
}
