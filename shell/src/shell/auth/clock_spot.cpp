#include "shell/auth/clock_spot.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>

namespace {
  // The heights tried for a row of digits, as shares of the short side; stacked rows get kStacked times as much.
  constexpr std::array<float, 6> kHeights{0.42F, 0.37F, 0.32F, 0.27F, 0.22F, 0.18F};
  constexpr float kStacked = 1.4F;
  constexpr float kWidest = 0.86F;
  constexpr float kNarrowest = 0.5F;
  constexpr float kSideMargin = 0.045F;
  // On a portrait screen the width decides.
  constexpr float kSidePerWidth = 0.62F;
  // Places are tried this many cells apart.
  constexpr int kStep = 2;

  // Behind: how much of the time the picture may cover, over every time that the clock can show.
  constexpr float kHiddenLeast = 0.045F;
  constexpr float kHiddenMost = 0.24F;
  constexpr float kHiddenBest = 0.15F;
  constexpr float kDigitHidden = 0.36F;
  constexpr float kAnyDigitHidden = 0.42F;
  constexpr float kMarkHidden = 0.25F;
  constexpr float kCutFrom = 0.22F;
  constexpr int kCutMost = 2;
  constexpr float kOpenHidden = 0.02F;
  // A letter that ends at a seam (Sums::seam); one stroke of four digits is about 0.004 of their ink.
  constexpr float kSeamCost = 72.0F;
  // Of the places behind something, the best of each block of this many cells is kept, and this many are drawn to see
  // whether the time stays readable.
  constexpr int kBlock = 24;
  constexpr int kDrawn = 12;
  constexpr float kDrawnHeight = 120.0F;
  // Over: small, and clear of the middle of what it covers.
  constexpr float kOverHeight = 0.25F;

  constexpr std::size_t kMark = 10;
  // The digit with the most ink stands for all where only the picture under the letters counts.
  constexpr std::size_t kFullest = 8;

  // Row sums of a scene, so that a run of cells costs two reads.
  class RowSums {
  public:
    template <typename Value> RowSums(int columns, int rows, Value value) : m_stride(columns + 1), m_rows(rows) {
      m_sums.resize(static_cast<std::size_t>(m_stride) * static_cast<std::size_t>(rows + 1));
      m_blocks.resize(m_sums.size());
      for (int y = 0; y < rows; ++y) {
        float sum = 0.0F;
        for (int x = 0; x < columns; ++x) {
          sum += value(x, y);
          m_sums[at(x + 1, y)] = sum;
          m_blocks[at(x + 1, y + 1)] = m_blocks[at(x + 1, y)] + static_cast<double>(sum);
        }
      }
    }
    [[nodiscard]] float run(int y, int from, int to) const { return m_sums[at(to, y)] - m_sums[at(from, y)]; }
    // The mean over the cells of a box, cut to the scene.
    [[nodiscard]] float mean(int x0, int y0, int x1, int y1) const {
      x0 = std::clamp(x0, 0, m_stride - 1);
      x1 = std::clamp(x1, x0, m_stride - 1);
      y0 = std::clamp(y0, 0, m_rows);
      y1 = std::clamp(y1, y0, m_rows);
      const int cells = (x1 - x0) * (y1 - y0);
      return cells == 0 ? 0.0F
                        : static_cast<float>(
                              (m_blocks[at(x1, y1)] - m_blocks[at(x0, y1)] - m_blocks[at(x1, y0)] + m_blocks[at(x0, y0)])
                              / cells
                          );
    }

  private:
    [[nodiscard]] std::size_t at(int x, int y) const {
      return static_cast<std::size_t>(y) * static_cast<std::size_t>(m_stride) + static_cast<std::size_t>(x);
    }
    int m_stride;
    int m_rows;
    std::vector<float> m_sums;
    // Over the rows above as well.
    std::vector<double> m_blocks;
  };

  struct Sums {
    RowSums front;
    // How much the picture changes from cell to cell, where nothing stands in front.
    RowSums detail;
    RowSums luma;
    RowSums lumaSquared;
    // Where the front ends in the middle of one thing, like a table that goes away from the viewer: nothing in the
    // picture shows why a letter would end there, so it looks cut off, not covered.
    RowSums seam;
    bool anyFront = false;
  };

  Sums sumsOf(const SpotScene& scene) {
    const auto index = [&](int x, int y) {
      return static_cast<std::size_t>(y) * static_cast<std::size_t>(scene.columns) + static_cast<std::size_t>(x);
    };
    const auto luma = [&](int x, int y) {
      return static_cast<float>(scene.luma[index(std::clamp(x, 0, scene.columns - 1), std::clamp(y, 0, scene.rows - 1))])
          / 255.0F;
    };
    const auto front = [&](int x, int y) {
      return scene.front.empty() ? 0.0F : static_cast<float>(scene.front[index(x, y)]) / 255.0F;
    };
    const auto detail = [&](int x, int y) {
      const float dx = (luma(x + 1, y) - luma(x - 1, y)) * 0.5F;
      const float dy = (luma(x, y + 1) - luma(x, y - 1)) * 0.5F;
      return std::min(1.0F, std::hypot(dx, dy) * 9.0F) * (1.0F - front(x, y));
    };
    const auto seam = [&](int x, int y) {
      constexpr int kReach = 3;
      constexpr float kEdge = 0.12F;
      const auto top = [&](int u, int v) {
        return u >= 0 && u < scene.columns && v >= 1 && v < scene.rows && front(u, v) >= 0.5F && front(u, v - 1) < 0.5F;
      };
      if (scene.front.empty() || !top(x, y)) {
        return 0.0F;
      }
      // Only an edge that runs level: along a blade or a wall a letter ends at a slant, which reads as covered.
      for (int u = x - 2; u <= x + 2; ++u) {
        if (!top(u, y - 1) && !top(u, y) && !top(u, y + 1)) {
          return 0.0F;
        }
      }
      // The two sides of the front's edge, as far as a letter shows them.
      std::array<float, 2> sum{};
      std::array<int, 2> count{};
      for (int v = std::max(0, y - kReach); v <= std::min(scene.rows - 1, y + kReach); ++v) {
        for (int u = std::max(0, x - kReach); u <= std::min(scene.columns - 1, x + kReach); ++u) {
          const std::size_t side = front(u, v) >= 0.5F ? 1 : 0;
          sum[side] += luma(u, v);
          ++count[side];
        }
      }
      if (count[0] == 0) {
        return 0.0F;
      }
      const float step = std::abs(sum[0] / static_cast<float>(count[0]) - sum[1] / static_cast<float>(count[1]));
      return std::clamp(1.0F - step / kEdge, 0.0F, 1.0F);
    };
    return {
        .front = RowSums(scene.columns, scene.rows, front),
        .detail = RowSums(scene.columns, scene.rows, detail),
        .luma = RowSums(scene.columns, scene.rows, luma),
        .lumaSquared = RowSums(scene.columns, scene.rows, [&](int x, int y) { return luma(x, y) * luma(x, y); }),
        .seam = RowSums(scene.columns, scene.rows, seam),
        .anyFront = std::ranges::any_of(scene.front, [](std::uint8_t cell) { return cell >= 128; }),
    };
  }

  // A letter in scene cells about its origin, as runs of ink.
  struct Letter {
    struct Run {
      int y = 0;
      int from = 0;
      int to = 0;
    };
    std::vector<Run> runs;
    int ink = 0;
    int left = 0;
    int right = 0;
    int top = 0;
    int bottom = 0;
  };

  // `raster` with `sx`, `sy` cells to one of its pixels.
  Letter letterOf(const TextAlphaRaster& raster, float sx, float sy) {
    constexpr float kInk = 0.4F;
    Letter letter;
    if (raster.alpha.empty()) {
      return letter;
    }
    const float originX = raster.left * raster.scale;
    const float originY = raster.top * raster.scale;
    letter.left = static_cast<int>(std::floor(originX * sx));
    letter.right = static_cast<int>(std::ceil((originX + static_cast<float>(raster.width)) * sx));
    letter.top = static_cast<int>(std::floor(originY * sy));
    letter.bottom = static_cast<int>(std::ceil((originY + static_cast<float>(raster.height)) * sy));
    const auto span = [](int cell, float size, float origin, int count) {
      const float from = static_cast<float>(cell) / size - origin;
      const int first = std::clamp(static_cast<int>(std::lround(from)), 0, count);
      return std::pair{first, std::clamp(static_cast<int>(std::lround(from + 1.0F / size)), first, count)};
    };
    const float whole = 1.0F / (sx * sy);
    for (int y = letter.top; y < letter.bottom; ++y) {
      const auto [y0, y1] = span(y, sy, originY, raster.height);
      bool open = false;
      for (int x = letter.left; x < letter.right; ++x) {
        const auto [x0, x1] = span(x, sx, originX, raster.width);
        std::uint32_t sum = 0;
        for (int v = y0; v < y1; ++v) {
          const std::uint8_t* row = raster.alpha.data() + static_cast<std::ptrdiff_t>(v) * raster.width;
          for (int u = x0; u < x1; ++u) {
            sum += row[u];
          }
        }
        const bool ink = static_cast<float>(sum) >= kInk * 255.0F * whole;
        if (ink && !open) {
          letter.runs.push_back({.y = y, .from = x, .to = x + 1});
        } else if (ink) {
          letter.runs.back().to = x + 1;
        }
        letter.ink += ink ? 1 : 0;
        open = ink;
      }
    }
    return letter;
  }

  // The share of `letter` that `sums` holds with its origin at x, y; the whole letter must be on the scene.
  float shareUnder(const RowSums& sums, const Letter& letter, int x, int y) {
    float sum = 0.0F;
    for (const Letter::Run& run : letter.runs) {
      sum += sums.run(y + run.y, x + run.from, x + run.to);
    }
    return sum / static_cast<float>(std::max(1, letter.ink));
  }

  // The clock at one size, in cells.
  struct Sized {
    struct Slot {
      int x = 0;
      int y = 0;
      std::uint16_t digits = 0;
    };
    std::array<Letter, 11> letters;
    std::vector<Slot> slots;
    int width = 0;
    int inkTop = 0;
    int inkBottom = 0;
    float size = 0.0F;
    // The digits' height as a share of the short side.
    float height = 0.0F;
  };

  Sized sizedClock(const ClockCut& cut, float size, float cell, float height) {
    const auto cells = [cell](float px) { return static_cast<int>(std::lround(px / cell)); };
    Sized sized{
        .width = cells(cut.width * size),
        .inkTop = cells(cut.inkTop * size),
        .inkBottom = cells(cut.inkBottom * size),
        .size = size,
        .height = height,
    };
    for (std::size_t i = 0; i < cut.glyphs.size(); ++i) {
      const float scale = size / cut.unit / cell / cut.glyphs[i].scale;
      sized.letters[i] = letterOf(cut.glyphs[i], scale, scale * cut.stretch);
    }
    for (const ClockCut::Line& line : cut.lines) {
      const float left = (cut.width - line.width) * 0.5F;
      for (const ClockCut::Slot& slot : line.slots) {
        sized.slots.push_back(
            {.x = cells((left + slot.x) * size), .y = cells(line.baseline * size), .digits = slot.digits}
        );
      }
    }
    return sized;
  }

  // What the picture hides of the clock at a place, over every time.
  struct Hidden {
    float mean = 0.0F;
    // Of a digit place, as its digits come: on average in the worst place, and the worst digit in any.
    float place = 0.0F;
    float digit = 0.0F;
    float mark = 0.0F;
    int cut = 0;
  };

  class HiddenMaps {
  public:
    HiddenMaps(const Sums& sums, const Sized& sized, int columns, int rows)
        : m_sums(sums), m_sized(sized), m_columns(columns), m_rows(rows) {
      for (auto& map : m_maps) {
        map.assign(static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows), -1.0F);
      }
    }
    [[nodiscard]] Hidden at(int x, int y) {
      Hidden hidden;
      int places = 0;
      for (const Sized::Slot& slot : m_sized.slots) {
        if (slot.digits == 0) {
          hidden.mark = std::max(hidden.mark, share(kMark, x + slot.x, y + slot.y));
          continue;
        }
        float sum = 0.0F;
        for (std::size_t digit = 0; digit < 10; ++digit) {
          if ((slot.digits >> digit & 1U) != 0) {
            const float one = share(digit, x + slot.x, y + slot.y);
            sum += one;
            hidden.digit = std::max(hidden.digit, one);
          }
        }
        const float mean = sum / static_cast<float>(std::popcount(slot.digits));
        hidden.mean += mean;
        hidden.place = std::max(hidden.place, mean);
        hidden.cut += mean > kCutFrom ? 1 : 0;
        ++places;
      }
      hidden.mean /= static_cast<float>(std::max(1, places));
      return hidden;
    }

  private:
    [[nodiscard]] float share(std::size_t letter, int x, int y) {
      const Letter& shape = m_sized.letters[letter];
      if (x + shape.left < 0 || x + shape.right > m_columns || y + shape.top < 0 || y + shape.bottom > m_rows) {
        return 1.0F;
      }
      if (x < 0 || y < 0 || x >= m_columns || y >= m_rows) {
        return shareUnder(m_sums.front, shape, x, y);
      }
      float& known =
          m_maps[letter][static_cast<std::size_t>(y) * static_cast<std::size_t>(m_columns) + static_cast<std::size_t>(x)];
      if (known < 0.0F) {
        known = shareUnder(m_sums.front, shape, x, y);
      }
      return known;
    }
    const Sums& m_sums;
    const Sized& m_sized;
    int m_columns;
    int m_rows;
    // By a letter's origin; under 0 = not known yet.
    std::array<std::vector<float>, 11> m_maps;
  };

  struct Found {
    float score = std::numeric_limits<float>::lowest();
    // The block's left edge and top, in cells.
    int x = 0;
    int y = 0;
    float size = 0.0F;
    std::size_t cut = 0;
  };

  struct Finds {
    // By cut, size and block.
    std::map<std::tuple<std::size_t, float, int, int>, Found> behind;
    std::optional<Found> open;
    std::optional<Found> over;
    static void take(std::optional<Found>& best, const Found& found) {
      if (!best || found.score > best->score) {
        best = found;
      }
    }
  };

  // Tries every place for the clock at one size.
  void tryPlaces(
      Finds& finds, const SpotScene& scene, const Sums& sums, const ClockSpotInput& input, const Sized& sized,
      std::size_t cut, bool kept
  ) {
    const float cell = input.sh / static_cast<float>(scene.rows);
    const int inkHeight = sized.inkBottom - sized.inkTop;
    const int side = static_cast<int>(std::ceil(kSideMargin * static_cast<float>(scene.columns)));
    const int firstY = static_cast<int>(std::ceil(input.top / cell)) - sized.inkTop;
    const int lastY = static_cast<int>(std::floor(input.bottom / cell)) - sized.inkBottom;
    HiddenMaps maps(sums, sized, scene.columns, scene.rows);
    const float large = 1.5F * std::pow(sized.height / kHeights.front(), 0.6F);
    for (int y = firstY; y <= lastY; y += kStep) {
      const int inkTop = y + sized.inkTop;
      const int inkBottom = y + sized.inkBottom;
      const float middleY = (static_cast<float>(inkTop + inkBottom) * 0.5F) / static_cast<float>(scene.rows);
      for (int x = side; x + sized.width <= scene.columns - side; x += kStep) {
        const float middleX =
            (static_cast<float>(x) + static_cast<float>(sized.width) * 0.5F) / static_cast<float>(scene.columns);
        const float place = large - 1.1F * std::abs(middleX - 0.5F) - 0.9F * std::abs(middleY - 0.36F);
        // No place gains more than what is left of the picture's own part.
        const bool any = sums.anyFront && sums.front.mean(x, inkTop, x + sized.width, inkBottom) > 0.0F;
        const Found here{.x = x, .y = y, .size = sized.size, .cut = cut};
        const auto under = [&](const RowSums& of) {
          if (sized.slots.empty()) {
            return of.mean(x, inkTop, x + sized.width, inkBottom);
          }
          float sum = 0.0F;
          int count = 0;
          for (const Sized::Slot& slot : sized.slots) {
            const Letter& shape = sized.letters[slot.digits == 0 ? kMark : kFullest];
            if (slot.digits != 0
                && x + slot.x + shape.left >= 0
                && x + slot.x + shape.right <= scene.columns
                && y + slot.y + shape.top >= 0
                && y + slot.y + shape.bottom <= scene.rows) {
              sum += shareUnder(of, shape, x + slot.x, y + slot.y);
              ++count;
            }
          }
          return sum / static_cast<float>(std::max(1, count));
        };
        const Hidden hidden = !any      ? Hidden{}
            : sized.slots.empty()       ? Hidden{.mean = sums.front.mean(x, inkTop, x + sized.width, inkBottom)}
                                        : maps.at(x, y);
        const float detail = under(sums.detail);
        const float luma = under(sums.luma);
        const float uneven = std::sqrt(std::max(0.0F, under(sums.lumaSquared) - luma * luma));
        const float base = place - 0.5F * uneven;
        const auto scored = [&](float score) {
          Found found = here;
          found.score = score;
          return found;
        };
        if (hidden.mean <= kOpenHidden && hidden.mark <= kOpenHidden) {
          Finds::take(finds.open, scored(base - 2.6F * detail - 0.25F));
        } else if (input.behind
                   && !sized.slots.empty()
                   && hidden.mean >= kHiddenLeast
                   && hidden.mean <= kHiddenMost
                   && hidden.place <= kDigitHidden
                   && hidden.digit <= kAnyDigitHidden
                   && hidden.mark <= kMarkHidden
                   && hidden.cut <= kCutMost) {
          const float off = (hidden.mean - kHiddenBest) / 0.08F;
          const Found found =
              scored(base + 0.9F * std::exp(-off * off) - 1.6F * detail - kSeamCost * under(sums.seam));
          const auto [best, first] = finds.behind.try_emplace({cut, sized.size, x / kBlock, y / kBlock}, found);
          if (!first && found.score > best->second.score) {
            best->second = found;
          }
        }
        const float top = static_cast<float>(inkTop) / static_cast<float>(scene.rows);
        const float bottom = static_cast<float>(inkTop + inkHeight) / static_cast<float>(scene.rows);
        if (any && (kept || (sized.height <= kOverHeight && (bottom <= 0.36F || top >= 0.40F)))) {
          const float all = sums.detail.mean(x, inkTop, x + sized.width, inkBottom);
          Finds::take(finds.over, scored(base - 9.0F * all - 1.2F * hidden.mean - 0.6F));
        }
      }
    }
  }

  ClockSpot spotOf(const Found& found, const ClockCut& cut, float cell) {
    return {
        .cut = found.cut,
        .x = std::round(static_cast<float>(found.x) * cell + cut.width * found.size * 0.5F),
        .y = std::round(static_cast<float>(found.y) * cell),
        .size = std::floor(found.size),
    };
  }

  // The digits of `cut` as they stand at `spot`, each digit place showing 0, then 1 to 9, with `scale` pixels to a
  // surface px.
  std::vector<GlassCoverage> facesAt(const ClockCut& cut, const ClockSpot& spot, float scale) {
    // With the glass's own margin, since what counts is all that stands in front in the box.
    const float top = cut.inkTop * spot.size - kGlassShapeMargin;
    const float side = -kGlassShapeMargin;
    const float width = cut.width * spot.size + 2.0F * kGlassShapeMargin;
    const float height = cut.inkBottom * spot.size + kGlassShapeMargin - top;
    GlassCoverage blank{
        .pixelWidth = std::max(1, static_cast<int>(std::ceil(width * scale))),
        .pixelHeight = std::max(1, static_cast<int>(std::ceil(height * scale))),
        .x = static_cast<int>(spot.x - width * 0.5F),
        .y = static_cast<int>(spot.y + top),
        .width = static_cast<int>(std::ceil(width)),
        .height = static_cast<int>(std::ceil(height)),
    };
    blank.alpha.assign(static_cast<std::size_t>(blank.pixelWidth) * static_cast<std::size_t>(blank.pixelHeight), 0);
    std::vector<GlassCoverage> faces(10, blank);
    const auto draw = [&](GlassCoverage& face, const TextAlphaRaster& glyph, float x, float baseline) {
      // Pixels of the face to one of the raster.
      const float across = scale * spot.size / cut.unit / glyph.scale;
      const float down = across * cut.stretch;
      const float left = x * scale + glyph.left * glyph.scale * across;
      const float upper = baseline * scale + glyph.top * glyph.scale * down;
      const auto cells = [](float from, float length, int count) {
        const int first = std::clamp(static_cast<int>(std::ceil(from - 0.5F)), 0, count);
        return std::pair{first, std::clamp(static_cast<int>(std::ceil(from + length - 0.5F)), first, count)};
      };
      const auto [y0, y1] = cells(upper, static_cast<float>(glyph.height) * down, face.pixelHeight);
      const auto [x0, x1] = cells(left, static_cast<float>(glyph.width) * across, face.pixelWidth);
      const auto from = [](int at, float start, float step, int count) {
        return static_cast<std::size_t>(
            std::clamp(static_cast<int>((static_cast<float>(at) + 0.5F - start) / step), 0, count - 1)
        );
      };
      for (int v = y0; v < y1; ++v) {
        const std::uint8_t* row =
            glyph.alpha.data() + from(v, upper, down, glyph.height) * static_cast<std::size_t>(glyph.width);
        std::uint8_t* to =
            face.alpha.data() + static_cast<std::size_t>(v) * static_cast<std::size_t>(face.pixelWidth);
        for (int u = x0; u < x1; ++u) {
          to[u] = std::max(to[u], row[from(u, left, across, glyph.width)]);
        }
      }
    };
    for (std::size_t digit = 0; digit < faces.size(); ++digit) {
      for (const ClockCut::Line& line : cut.lines) {
        for (const ClockCut::Slot& slot : line.slots) {
          const TextAlphaRaster& glyph = cut.glyphs[slot.digits == 0 ? kMark : digit];
          if (!glyph.alpha.empty()) {
            draw(
                faces[digit], glyph, ((cut.width - line.width) * 0.5F + slot.x) * spot.size - side,
                line.baseline * spot.size - top
            );
          }
        }
      }
    }
    return faces;
  }

  // The best place behind something that beats `open` and leaves the time readable.
  std::optional<Found> bestBehind(const Finds& finds, const ClockSpotInput& input, float cell) {
    std::vector<Found> places;
    for (const auto& [key, found] : finds.behind) {
      if (!finds.open || found.score >= finds.open->score) {
        places.push_back(found);
      }
    }
    std::ranges::sort(places, std::ranges::greater{}, &Found::score);
    if (!input.reads) {
      return places.empty() ? std::nullopt : std::optional(places.front());
    }
    for (const Found& found : places | std::views::take(kDrawn)) {
      const ClockCut& cut = input.cuts[found.cut];
      const ClockSpot spot = spotOf(found, cut, cell);
      // A small drawing rules most out; the last word has the size it is shown at.
      if (input.reads(facesAt(cut, spot, std::min(1.0F, kDrawnHeight / (cut.inkBottom - cut.inkTop) / spot.size)))
          && input.reads(facesAt(cut, spot, 1.0F))) {
        return found;
      }
    }
    return std::nullopt;
  }

  void placeDate(ClockSpot& spot, const SpotScene& scene, const Sums& sums, const ClockSpotInput& input) {
    const ClockCut& cut = input.cuts[spot.cut];
    const float inkTop = spot.y + cut.inkTop * spot.size;
    const float inkBottom = spot.y + cut.inkBottom * spot.size;
    spot.dateX = spot.x;
    spot.dateY = inkTop - input.dateGap - input.dateHeight;
    if (input.dateWidth <= 0.0F) {
      return;
    }
    const float cellX = input.sw / static_cast<float>(scene.columns);
    const float cellY = input.sh / static_cast<float>(scene.rows);
    const auto mean = [&](const RowSums& of, float x, float y) {
      const auto cells = [](float px, float cell, bool up) {
        return static_cast<int>(up ? std::ceil(px / cell) : std::floor(px / cell));
      };
      return of.mean(
          cells(x - input.dateWidth * 0.5F, cellX, false), cells(y, cellY, false),
          cells(x + input.dateWidth * 0.5F, cellX, true), cells(y + input.dateHeight, cellY, true)
      );
    };
    const float reach = std::max(0.0F, (cut.width * spot.size - input.dateWidth) * 0.5F);
    float best = std::numeric_limits<float>::max();
    constexpr int kPlaces = 8;
    for (const bool below : {false, true}) {
      const float y = below ? inkBottom + input.dateGap : inkTop - input.dateGap - input.dateHeight;
      if (y < input.dateHeight || y + input.dateHeight > input.sh * kClockDateLowest) {
        continue;
      }
      // A clock that the user put somewhere keeps its date at its middle.
      if (input.at) {
        spot.dateY = y;
        break;
      }
      for (int i = -kPlaces; i <= kPlaces; ++i) {
        const float share = static_cast<float>(i) / static_cast<float>(kPlaces);
        const float x = spot.x + reach * share;
        // A picture's own edge through the date is worse than a date off the middle.
        const float cost = 8.0F * mean(sums.front, x, y)
            + 2.0F * mean(sums.detail, x, y)
            + 0.2F * std::abs(share)
            + (below ? 1.0F : 0.0F);
        if (cost < best) {
          best = cost;
          spot.dateX = x;
          spot.dateY = y;
        }
      }
    }
    spot.dateGrey = mean(sums.luma, spot.dateX, spot.dateY);
    spot.dateDetail = mean(sums.detail, spot.dateX, spot.dateY);
  }

  // The clock where the user put it, at the size that the user gave it; one without a size fits the screen.
  ClockSpot fixedSpot(const SpotScene& scene, const Sums& sums, const ClockSpotInput& input, float shortSide, float cell) {
    const ClockCut& cut = input.cuts.front();
    const float ink = std::max(0.1F, cut.inkBottom - cut.inkTop);
    const float margin = kSideMargin * input.sw;
    const float rows = cut.lines.size() > 1 || cut.lines.empty() ? kStacked : 1.0F;
    ClockSpot spot{.kind = ClockSpot::Kind::Open};
    spot.size = std::floor(
        input.size > 0.0F ? input.size
                          : std::min({
                                kHeights[2] * rows * shortSide / ink,
                                (input.bottom - input.top) / ink,
                                (input.sw - 2.0F * margin) / std::max(0.1F, cut.width),
                            })
    );
    const float halfW = cut.width * spot.size * 0.5F;
    const float halfH = ink * spot.size * 0.5F;
    spot.x = std::round(std::clamp(input.at->first, 0.0F, input.sw));
    const float middle = std::clamp(input.at->second, 0.0F, input.sh);
    spot.y = std::round(middle - halfH - cut.inkTop * spot.size);
    if (!sums.anyFront) {
      return spot;
    }
    const Sized sized = sizedClock(cut, spot.size, cell, spot.size * ink / shortSide);
    const int x = static_cast<int>(std::lround((spot.x - halfW) / cell));
    const int y = static_cast<int>(std::lround(spot.y / cell));
    const float hidden = sized.slots.empty()
        ? sums.front.mean(x, y + sized.inkTop, x + sized.width, y + sized.inkBottom)
        : HiddenMaps(sums, sized, scene.columns, scene.rows).at(x, y).mean;
    if (hidden > 0.0F) {
      // The user's own place: what hides part of it there is theirs to choose.
      spot.kind = input.behind ? ClockSpot::Kind::Behind : ClockSpot::Kind::Over;
    }
    return spot;
  }

} // namespace

SpotScene spotScene(const LumaGrid& screen, float sw, float sh) {
  SpotScene scene;
  if (screen.empty() || sw <= 0.0F || sh <= 0.0F) {
    return scene;
  }
  scene.rows = kSpotRows;
  scene.columns = std::max(1, static_cast<int>(std::lround(sw / sh * static_cast<float>(kSpotRows))));
  scene.luma.reserve(static_cast<std::size_t>(scene.columns) * static_cast<std::size_t>(scene.rows));
  // Between the coarse cells' middles, so that their edges are not taken for the picture's.
  const auto tap = [](int at, int count, int of) {
    const float place = (static_cast<float>(at) + 0.5F) / static_cast<float>(count) * static_cast<float>(of) - 0.5F;
    const int first = std::clamp(static_cast<int>(std::floor(place)), 0, of - 1);
    return std::tuple{first, std::min(first + 1, of - 1), std::clamp(place - static_cast<float>(first), 0.0F, 1.0F)};
  };
  const auto cell = [&](int x, int y) {
    return static_cast<float>(
        screen.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(screen.columns) + static_cast<std::size_t>(x)]
    );
  };
  for (int y = 0; y < scene.rows; ++y) {
    const auto [top, bottom, down] = tap(y, scene.rows, screen.rows);
    for (int x = 0; x < scene.columns; ++x) {
      const auto [left, right, across] = tap(x, scene.columns, screen.columns);
      scene.luma.push_back(static_cast<std::uint8_t>(std::lround(std::lerp(
          std::lerp(cell(left, top), cell(right, top), across), std::lerp(cell(left, bottom), cell(right, bottom), across),
          down
      ))));
    }
  }
  return scene;
}

ClockSpot clockSpot(const SpotScene& scene, const ClockSpotInput& input) {
  if (scene.empty() || input.cuts.empty() || input.sw <= 0.0F || input.sh <= 0.0F) {
    return {};
  }
  const Sums sums = sumsOf(scene);
  const float shortSide = std::min(input.sh, input.sw * kSidePerWidth);
  const float cell = input.sh / static_cast<float>(scene.rows);
  if (input.at) {
    ClockSpot spot = fixedSpot(scene, sums, input, shortSide, cell);
    placeDate(spot, scene, sums, input);
    spot.dateX = std::round(spot.dateX);
    spot.dateY = std::round(spot.dateY);
    return spot;
  }
  Finds finds;
  for (std::size_t i = 0; i < input.cuts.size(); ++i) {
    const ClockCut& cut = input.cuts[i];
    const float ink = cut.inkBottom - cut.inkTop;
    if (ink <= 0.0F || cut.width <= 0.0F) {
      continue;
    }
    if (input.size > 0.0F) {
      tryPlaces(
          finds, scene, sums, input, sizedClock(cut, input.size, cell, input.size * ink / shortSide), i, true
      );
      continue;
    }
    const float rows = cut.lines.size() > 1 || cut.lines.empty() ? kStacked : 1.0F;
    for (const float height : kHeights) {
      const float size = height * rows * shortSide / ink;
      const float width = cut.width * size;
      if (width <= kWidest * input.sw
          && (width >= kNarrowest * shortSide * (rows > 1.0F ? 0.5F : 1.0F) || height == kHeights.front())) {
        tryPlaces(finds, scene, sums, input, sizedClock(cut, size, cell, height), i, false);
      }
    }
  }
  ClockSpot spot;
  if (const auto behind = bestBehind(finds, input, cell)) {
    spot = spotOf(*behind, input.cuts[behind->cut], cell);
    spot.kind = ClockSpot::Kind::Behind;
  } else if (const auto& found = finds.open ? finds.open : finds.over) {
    spot = spotOf(*found, input.cuts[found->cut], cell);
    spot.kind = finds.open ? ClockSpot::Kind::Open : ClockSpot::Kind::Over;
  } else {
    // No size fits its band: the first cut, as large as the band allows, in the middle.
    const ClockCut& cut = input.cuts.front();
    const float ink = std::max(0.1F, cut.inkBottom - cut.inkTop);
    spot = {
        .kind = ClockSpot::Kind::Over,
        .x = std::round(input.sw * 0.5F),
        .size = std::floor(std::min({
            input.size > 0.0F ? input.size : shortSide * kHeights.back() / ink,
            (input.bottom - input.top) / ink,
            input.sw * kWidest / std::max(0.1F, cut.width),
        })),
    };
    spot.y = std::round(input.top - cut.inkTop * spot.size);
  }
  placeDate(spot, scene, sums, input);
  spot.dateX = std::round(spot.dateX);
  spot.dateY = std::round(spot.dateY);
  return spot;
}
