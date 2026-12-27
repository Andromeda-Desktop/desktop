// Random-path oracle tests, design edge cases, and 1600x1200 timing for page_stitcher.
#include "capture/page_stitcher.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <format>
#include <functional>
#include <print>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace page_stitcher;

namespace {

  int g_failures = 0;
  std::string g_where;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      if (g_failures <= 30) {
        std::println(stderr, "FAIL {}: {}", g_where, what);
      }
    }
  }

  struct Canvas {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;

    Canvas(int w, int h, std::array<std::uint8_t, 4> fill = {255, 255, 255, 255})
        : width(w), height(h), rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U) {
      for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
          set(x, y, fill);
        }
      }
    }

    void set(int x, int y, std::array<std::uint8_t, 4> px) {
      if (x < 0 || y < 0 || x >= width || y >= height) {
        return;
      }
      const std::size_t idx =
          (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4U;
      rgba[idx + 0] = px[0];
      rgba[idx + 1] = px[1];
      rgba[idx + 2] = px[2];
      rgba[idx + 3] = px[3];
    }

    void fillRect(int x0, int y0, int w, int h, std::array<std::uint8_t, 4> px) {
      const int xEnd = std::min(width, x0 + w);
      const int yEnd = std::min(height, y0 + h);
      for (int y = std::max(0, y0); y < yEnd; ++y) {
        for (int x = std::max(0, x0); x < xEnd; ++x) {
          set(x, y, px);
        }
      }
    }

    [[nodiscard]] const std::uint8_t* rowPtr(int y) const {
      return rgba.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4U;
    }

    [[nodiscard]] ScreencopyImage crop(int top, int h) const {
      ScreencopyImage out{
          .width = width,
          .height = h,
          .yInvert = false,
          .rgba = std::vector<std::uint8_t>(static_cast<std::size_t>(width) * static_cast<std::size_t>(h) * 4U),
      };
      const std::size_t rowBytes = static_cast<std::size_t>(width) * 4U;
      for (int y = 0; y < h; ++y) {
        std::memcpy(out.rgba.data() + static_cast<std::size_t>(y) * rowBytes, rowPtr(top + y), rowBytes);
      }
      return out;
    }
  };

  void swapRB(ScreencopyImage& img) {
    for (std::size_t i = 0; i + 3 < img.rgba.size(); i += 4) {
      std::swap(img.rgba[i], img.rgba[i + 2]);
    }
  }

  void flipY(ScreencopyImage& img) {
    const std::size_t rowBytes = static_cast<std::size_t>(img.width) * 4U;
    std::vector<std::uint8_t> tmp(rowBytes);
    for (int y = 0; y < img.height / 2; ++y) {
      std::uint8_t* a = img.rgba.data() + static_cast<std::size_t>(y) * rowBytes;
      std::uint8_t* b = img.rgba.data() + static_cast<std::size_t>(img.height - 1 - y) * rowBytes;
      std::memcpy(tmp.data(), a, rowBytes);
      std::memcpy(a, b, rowBytes);
      std::memcpy(b, tmp.data(), rowBytes);
    }
    img.yInvert = !img.yInvert;
  }

  ScreencopyImage cropHalfPixel(const Canvas& src, double top, int h) {
    ScreencopyImage out{
        .width = src.width,
        .height = h,
        .yInvert = false,
        .rgba = std::vector<std::uint8_t>(static_cast<std::size_t>(src.width) * static_cast<std::size_t>(h) * 4U),
    };
    const std::size_t rowBytes = static_cast<std::size_t>(src.width) * 4U;
    for (int y = 0; y < h; ++y) {
      const double sy = std::clamp(top + static_cast<double>(y), 0.0, static_cast<double>(src.height - 1));
      const int y0 = static_cast<int>(std::floor(sy));
      const int y1 = std::min(src.height - 1, y0 + 1);
      const double f = sy - static_cast<double>(y0);
      const std::uint8_t* r0 = src.rowPtr(y0);
      const std::uint8_t* r1 = src.rowPtr(y1);
      std::uint8_t* dst = out.rgba.data() + static_cast<std::size_t>(y) * rowBytes;
      for (std::size_t i = 0; i < rowBytes; ++i) {
        const double v = (1.0 - f) * r0[i] + f * r1[i];
        dst[i] = static_cast<std::uint8_t>(std::lround(v));
      }
    }
    return out;
  }

  void drawTextLine(
      Canvas& canvas, std::mt19937& rng, int y, int lineH, int leftMargin, int rightMargin,
      std::array<std::uint8_t, 4> ink, bool sparse = false
  ) {
    const int usable = std::max(8, canvas.width - leftMargin - rightMargin);
    const int maxLen = sparse ? std::max(6, usable / 3) : usable;
    const int len = std::uniform_int_distribution<int>(maxLen / 4, maxLen)(rng);
    int x = leftMargin;
    const int endX = std::min(canvas.width - rightMargin, leftMargin + len);
    while (x + 2 < endX) {
      const int word = std::uniform_int_distribution<int>(4, 20)(rng);
      const int wxEnd = std::min(endX, x + word);
      while (x + 1 < wxEnd) {
        const int gx = std::uniform_int_distribution<int>(2, 4)(rng);
        const int gw = std::min(gx, wxEnd - x);
        const int kind = std::uniform_int_distribution<int>(0, 4)(rng);
        if (kind == 0) {
          canvas.fillRect(x, y, 1, lineH, ink);
          canvas.fillRect(x, y + lineH / 2, gw, 1, ink);
        } else if (kind == 1) {
          canvas.fillRect(x, y, gw, 1, ink);
          canvas.fillRect(x, y + lineH - 1, gw, 1, ink);
          canvas.fillRect(x, y, 1, lineH, ink);
        } else if (kind == 2) {
          canvas.fillRect(x, y, gw, 1, ink);
          canvas.fillRect(x + gw / 2, y, 1, lineH, ink);
        } else if (kind == 3) {
          canvas.fillRect(x, y + 1, gw, std::max(1, lineH - 2), ink);
          if (gw >= 3 && lineH >= 4) {
            canvas.fillRect(
                x + 1, y + 2, gw - 2, lineH - 4, {canvas.rgba[0], canvas.rgba[1], canvas.rgba[2], canvas.rgba[3]}
            );
          }
        } else {
          canvas.fillRect(x, y + lineH / 3, gw, std::max(1, lineH / 2), ink);
        }
        x += gx + 1;
      }
      x += std::uniform_int_distribution<int>(3, 8)(rng);
    }
  }

  enum class PageKind : std::uint8_t {
    TextLight,
    TextDark,
    BlankPaper,
    EqualTable,
    Gradient,
    PhotoNoise,
    TextWithRepeatingBand,
  };

  Canvas makePage(PageKind kind, int width, int height, std::mt19937& rng) {
    switch (kind) {
    case PageKind::TextLight: {
      Canvas c(width, height, {252, 252, 250, 255});
      int y = 4;
      while (y + 10 < height) {
        if (std::uniform_int_distribution<int>(0, 6)(rng) == 0) {
          const int barW = std::uniform_int_distribution<int>(width / 5, width * 2 / 3)(rng);
          const auto col = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(30, 140)(rng));
          c.fillRect(8, y, barW, 8, {col, static_cast<std::uint8_t>(col + 25), 180, 255});
          y += 14;
        } else {
          const auto shade = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(15, 65)(rng));
          drawTextLine(c, rng, y, 8, 8, 8, {shade, shade, shade, 255});
          y += std::uniform_int_distribution<int>(11, 15)(rng);
        }
        if (std::uniform_int_distribution<int>(0, 5)(rng) == 0) {
          y += std::uniform_int_distribution<int>(6, 18)(rng);
        }
      }
      return c;
    }
    case PageKind::TextDark: {
      Canvas c(width, height, {18, 20, 24, 255});
      int y = 6;
      while (y + 10 < height) {
        const auto shade = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(46, 76)(rng));
        drawTextLine(c, rng, y, 7, 10, 10, {shade, shade, static_cast<std::uint8_t>(shade + 4), 255}, true);
        y += std::uniform_int_distribution<int>(14, 22)(rng);
      }
      return c;
    }
    case PageKind::BlankPaper: {
      const auto v = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(0, 255)(rng));
      return Canvas(width, height, {v, v, v, 255});
    }
    case PageKind::EqualTable: {
      const int period = std::array{16, 20, 24, 32}[std::uniform_int_distribution<int>(0, 3)(rng)];
      Canvas rowTile(width, period, {248, 248, 248, 255});
      rowTile.fillRect(0, period - 1, width, 1, {190, 190, 190, 255});
      rowTile.fillRect(width / 3, 0, 1, period, {210, 210, 210, 255});
      rowTile.fillRect(width * 2 / 3, 0, 1, period, {210, 210, 210, 255});
      drawTextLine(rowTile, rng, 4, std::max(4, period - 9), 6, width * 2 / 3 + 6, {40, 40, 40, 255});
      drawTextLine(rowTile, rng, 4, std::max(4, period - 9), width / 3 + 6, width / 3 + 6, {40, 40, 40, 255});
      Canvas c(width, height);
      const std::size_t rowBytes = static_cast<std::size_t>(width) * 4U;
      for (int y = 0; y < height; ++y) {
        std::memcpy(c.rgba.data() + static_cast<std::size_t>(y) * rowBytes, rowTile.rowPtr(y % period), rowBytes);
      }
      return c;
    }
    case PageKind::Gradient: {
      Canvas c(width, height);
      const int r0 = std::uniform_int_distribution<int>(0, 120)(rng);
      const int g0 = std::uniform_int_distribution<int>(0, 120)(rng);
      const int b0 = std::uniform_int_distribution<int>(0, 120)(rng);
      const int r1 = std::uniform_int_distribution<int>(135, 255)(rng);
      const int g1 = std::uniform_int_distribution<int>(135, 255)(rng);
      const int b1 = std::uniform_int_distribution<int>(135, 255)(rng);
      const int stepDiv = std::uniform_int_distribution<int>(1, 4)(rng);
      for (int y = 0; y < height; ++y) {
        const int sy = (y / stepDiv) * stepDiv;
        const double t = static_cast<double>(sy) / static_cast<double>(std::max(1, height - 1));
        const auto r = static_cast<std::uint8_t>(std::lround(r0 + (r1 - r0) * t));
        const auto g = static_cast<std::uint8_t>(std::lround(g0 + (g1 - g0) * t));
        const auto b = static_cast<std::uint8_t>(std::lround(b0 + (b1 - b0) * t));
        for (int x = 0; x < width; ++x) {
          c.set(x, y, {r, g, b, 255});
        }
      }
      return c;
    }
    case PageKind::PhotoNoise: {
      Canvas c(width, height);
      for (int y = 0; y < height; y += 8) {
        for (int x = 0; x < width; x += 8) {
          const auto r = static_cast<std::uint8_t>(rng() & 0xFFU);
          const auto g = static_cast<std::uint8_t>(rng() & 0xFFU);
          const auto b = static_cast<std::uint8_t>(rng() & 0xFFU);
          c.fillRect(x, y, 8, 8, {r, g, b, 255});
        }
      }
      for (std::size_t i = 0; i < c.rgba.size(); i += 4) {
        const int n = static_cast<int>(rng() % 31U) - 15;
        c.rgba[i + 0] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(c.rgba[i + 0]) + n, 0, 255));
        c.rgba[i + 1] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(c.rgba[i + 1]) + n, 0, 255));
        c.rgba[i + 2] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(c.rgba[i + 2]) + n, 0, 255));
      }
      return c;
    }
    case PageKind::TextWithRepeatingBand: {
      Canvas c = makePage(PageKind::TextLight, width, height, rng);
      const int bandStart = height / 3;
      const int bandH = std::max(48, std::min(120, height / 3));
      Canvas tile = makePage(PageKind::EqualTable, width, 24, rng);
      const std::size_t rowBytes = static_cast<std::size_t>(width) * 4U;
      for (int y = bandStart; y < bandStart + bandH && y < height; ++y) {
        std::memcpy(
            c.rgba.data() + static_cast<std::size_t>(y) * rowBytes, tile.rowPtr((y - bandStart) % 24), rowBytes
        );
      }
      return c;
    }
    }
    return Canvas(width, height);
  }

  std::vector<std::uint8_t> snapshotPage(const PageStitcher& s) {
    const ScreencopyImage img = s.image();
    return img.rgba;
  }

  bool pageEqualsSource(const PageStitcher& s, const Canvas& src, int covStart) {
    const std::size_t rowBytes = static_cast<std::size_t>(src.width) * 4U;
    if (s.width() != src.width) {
      return false;
    }
    for (int y = 0; y < s.height(); ++y) {
      const auto r = s.row(y);
      if (r.size() != rowBytes || std::memcmp(r.data(), src.rowPtr(covStart + y), rowBytes) != 0) {
        return false;
      }
    }
    return true;
  }

  // A join that stops short of the view's edge is right only where the rows it leaves out stayed in place since the
  // picture before: nothing then tells them from a bar over the page.
  bool mayBeBar(const ScreencopyImage& before, const ScreencopyImage& now, int rows, Edge at) {
    if (rows == 0) {
      return true;
    }
    const std::size_t rowBytes = static_cast<std::size_t>(now.width) * 4U;
    const std::size_t from = at == Edge::Start ? 0 : static_cast<std::size_t>(now.height - rows) * rowBytes;
    return rows > 0
        && rows <= now.height
        && std::memcmp(before.rgba.data() + from, now.rgba.data() + from, static_cast<std::size_t>(rows) * rowBytes)
        == 0;
  }

  // Seeds that once failed: 64908 joined four rows off, and in the others rows of a band that repeats were taken for a
  // bar.
  constexpr std::array<unsigned, 13> kFailedSeeds{25800, 31400, 45120, 48256, 49460, 53325, 59400,
                                                  60465, 64908, 66204, 68725, 69915, 78594};

  void testRandomRuns(unsigned runCount) {
    std::set<std::size_t> outcomesSeen;
    bool sawRecoveryAfterLost = false;
    bool sawScrollUpFirst = false;

    constexpr auto kOnce = static_cast<unsigned>(kFailedSeeds.size());
    for (unsigned run = 0; run < kOnce + runCount && g_failures == 0; ++run) {
      const unsigned seed = run < kOnce ? kFailedSeeds[run] : run - kOnce + 1;
      std::mt19937 rng(seed * 2654435761U);
      const int width = std::uniform_int_distribution<int>(64, 192)(rng);
      const int viewH = std::uniform_int_distribution<int>(100, 220)(rng);
      const int pageH = viewH + std::uniform_int_distribution<int>(250, 750)(rng);

      PageKind kind = PageKind::TextLight;
      const int pick = static_cast<int>(seed % 14U);
      if (pick <= 3) {
        kind = PageKind::TextLight;
      } else if (pick <= 5) {
        kind = PageKind::TextDark;
      } else if (pick <= 7) {
        kind = PageKind::PhotoNoise;
      } else if (pick <= 9) {
        kind = PageKind::Gradient;
      } else if (pick == 10) {
        kind = PageKind::EqualTable;
      } else if (pick == 11) {
        kind = PageKind::BlankPaper;
      } else {
        kind = PageKind::TextWithRepeatingBand;
      }

      const Canvas page = makePage(kind, width, pageH, rng);
      const bool repeating = (kind == PageKind::EqualTable || kind == PageKind::BlankPaper);

      Limits limits{};
      if (seed % 5U == 0U) {
        limits.maxRows = viewH + std::uniform_int_distribution<int>(60, 260)(rng);
      }
      if (seed % 7U == 0U) {
        limits.maxPixels =
            static_cast<std::int64_t>(width) * (viewH + std::uniform_int_distribution<int>(60, 260)(rng));
      }
      PageStitcher stitcher(limits);

      const int maxY = pageH - viewH;
      int y = std::uniform_int_distribution<int>(0, maxY)(rng);
      int covStart = y;
      int covEnd = y + viewH;
      int lastAcceptedY = y;
      bool afterLost = false;
      int steps = std::uniform_int_distribution<int>(18, 36)(rng);

      const bool scrollUpFirst = (seed % 4U == 0U && y > 40);
      ScreencopyImage previous;
      for (int step = 0; step < steps && g_failures == 0; ++step) {
        if (step > 0) {
          if (step == 1 && scrollUpFirst) {
            const int d = std::uniform_int_distribution<int>(20, std::min(y, viewH - 70))(rng);
            y -= d;
          } else {
            const int roll = std::uniform_int_distribution<int>(0, 9)(rng);
            if (roll <= 2) {
              y = std::min(maxY, y + std::uniform_int_distribution<int>(1, viewH - 50)(rng));
            } else if (roll <= 4) {
              y = std::max(0, y - std::uniform_int_distribution<int>(1, viewH - 50)(rng));
            } else if (roll == 5) {
              y = lastAcceptedY;
            } else if (roll == 6) {
              y = std::uniform_int_distribution<int>(0, maxY)(rng);
            } else if (roll == 7) {
              const int jump = std::uniform_int_distribution<int>(viewH + 10, viewH + 250)(rng);
              y = (y + jump <= maxY) ? (y + jump) : std::max(0, y - jump);
            } else if (roll == 8) {
              // Step back near the covered interval so Lost can recover.
              const int low = std::max(0, covStart - viewH / 2);
              const int high = std::min(maxY, covEnd - viewH / 2);
              y = std::uniform_int_distribution<int>(low, std::max(low, high))(rng);
            } else {
              const int d = std::uniform_int_distribution<int>(1, 35)(rng);
              y = (rng() & 1U) ? std::min(maxY, y + d) : std::max(0, y - d);
            }
          }
        }
        g_where = std::format(
            "random seed={} kind={} step={} y={} cov=[{},{})", seed, static_cast<int>(kind), step, y, covStart, covEnd
        );

        ScreencopyImage frame = page.crop(y, viewH);
        const bool hadPage = !stitcher.empty();
        const int beforeH = stitcher.height();
        const int beforeHead = stitcher.headRows();
        const int beforeFoot = stitcher.footRows();
        const std::vector<std::uint8_t> beforeBytes =
            (step == 0) ? std::vector<std::uint8_t>{} : snapshotPage(stitcher);

        const Outcome out = stitcher.add(frame);
        outcomesSeen.insert(out.index());

        if (step == 0) {
          check(std::holds_alternative<Started>(out), "first frame must return Started");
          check(stitcher.width() == width && stitcher.height() == viewH, "wrong size after Started");
          check(pageEqualsSource(stitcher, page, covStart), "Started bytes differ from source");
          lastAcceptedY = y;
          previous = std::move(frame);
          continue;
        }

        const ScreencopyImage before = std::exchange(previous, frame);
        check(hadPage, "page unexpectedly empty");
        if (const auto* grew = std::get_if<Grew>(&out)) {
          check(!repeating, "repeating page must never produce Grew");
          check(grew->rows > 0, "Grew with non-positive rows");
          if (grew->at == Edge::End) {
            covEnd += grew->rows;
            const int leftOut = y + viewH - covEnd;
            check(
                mayBeBar(before, frame, leftOut, Edge::End),
                std::format("Grew End wrong shift: {} rows short of the view", leftOut)
            );
          } else {
            covStart -= grew->rows;
            const int leftOut = covStart - y;
            check(
                mayBeBar(before, frame, leftOut, Edge::Start),
                std::format("Grew Start wrong shift: {} rows short of the view", leftOut)
            );
            if (step == 1 && scrollUpFirst) {
              sawScrollUpFirst = true;
            }
          }
          check(stitcher.height() == beforeH + grew->rows, "height mismatch after Grew");
          check(stitcher.height() == covEnd - covStart, "covered height mismatch");
          check(stitcher.height() <= limits.maxRows, "exceeded maxRows");
          check(
              static_cast<std::int64_t>(stitcher.width()) * stitcher.height() <= limits.maxPixels, "exceeded maxPixels"
          );
          check(pageEqualsSource(stitcher, page, covStart), "page bytes differ from source after Grew");
          if (afterLost) {
            sawRecoveryAfterLost = true;
            afterLost = false;
          }
          lastAcceptedY = y;
        } else if (const auto* seen = std::get_if<Seen>(&out)) {
          check(!repeating, "repeating page must never produce Seen");
          check(seen->offset >= 0 && seen->offset + viewH <= covEnd - covStart, "Seen offset out of bounds");
          check(
              y == covStart + seen->offset,
              std::format("Seen mismatch: y={}, covStart+offset={}", y, covStart + seen->offset)
          );
          check(stitcher.height() == beforeH, "height changed on Seen");
          check(pageEqualsSource(stitcher, page, covStart), "page bytes differ from source after Seen");
          afterLost = false;
          lastAcceptedY = y;
        } else if (std::holds_alternative<Same>(out)) {
          if (!repeating) {
            check(y == lastAcceptedY, std::format("Same at shifted y={} (last={})", y, lastAcceptedY));
          }
          check(
              stitcher.height() == beforeH && stitcher.headRows() == beforeHead && stitcher.footRows() == beforeFoot,
              "geometry changed on Same"
          );
          check(snapshotPage(stitcher) == beforeBytes, "bytes changed on Same");
        } else if (std::holds_alternative<Lost>(out)) {
          check(
              stitcher.height() == beforeH && stitcher.headRows() == beforeHead && stitcher.footRows() == beforeFoot,
              "geometry changed on Lost"
          );
          check(snapshotPage(stitcher) == beforeBytes, "bytes changed on Lost");
          afterLost = true;
        } else if (std::holds_alternative<Full>(out)) {
          check(
              stitcher.height() == beforeH && stitcher.headRows() == beforeHead && stitcher.footRows() == beforeFoot,
              "geometry changed on Full"
          );
          check(snapshotPage(stitcher) == beforeBytes, "bytes changed on Full");
          const bool wouldEndGrow = (y + viewH > covEnd);
          const bool wouldStartGrow = (y < covStart);
          check(wouldEndGrow || wouldStartGrow, "Full returned when frame already inside covered span");
          const int newH = wouldEndGrow ? (y + viewH - covStart) : (covEnd - y);
          check(
              newH > limits.maxRows || static_cast<std::int64_t>(width) * newH > limits.maxPixels,
              "Full returned when within limits"
          );
        } else {
          check(false, "Started returned twice");
        }
      }
    }

    g_where = "random coverage";
    check(
        outcomesSeen.size() == std::variant_size_v<Outcome>,
        std::format("only {} of {} outcomes exercised", outcomesSeen.size(), std::variant_size_v<Outcome>)
    );
    check(sawRecoveryAfterLost, "never recovered with Grew after Lost");
    check(sawScrollUpFirst, "never exercised scrolled-up-first");
  }

  void drawChrome(Canvas& dst, int headH, int footH, int sidebarW = 0) {
    if (headH > 0) {
      dst.fillRect(0, 0, dst.width, headH, {38, 52, 78, 255});
      dst.fillRect(0, headH - 2, dst.width, 2, {190, 205, 225, 255});
      dst.fillRect(14, std::max(2, headH / 4), 24, std::max(4, headH / 2), {240, 180, 60, 255});
      dst.fillRect(50, std::max(2, headH / 3), dst.width / 3, std::max(4, headH / 3), {235, 240, 248, 255});
    }
    if (footH > 0) {
      const int y0 = dst.height - footH;
      dst.fillRect(0, y0, dst.width, footH, {44, 48, 56, 255});
      dst.fillRect(0, y0, dst.width, 2, {170, 178, 190, 255});
      dst.fillRect(20, y0 + std::max(2, footH / 3), dst.width / 4, std::max(4, footH / 3), {220, 226, 234, 255});
    }
    if (sidebarW > 0) {
      const int top = headH;
      const int h = dst.height - headH - footH;
      dst.fillRect(0, top, sidebarW, h, {236, 239, 245, 255});
      dst.fillRect(sidebarW - 1, top, 1, h, {180, 186, 198, 255});
      for (int y = top + 16; y + 10 < dst.height - footH; y += 28) {
        dst.fillRect(12, y, std::max(8, sidebarW - 28), 8, {70, 82, 102, 255});
      }
    }
  }

  void drawScrollbar(ScreencopyImage& frame, int barW, int top, int thumbY, int thumbH, int bottom) {
    const int x0 = frame.width - barW;
    const std::size_t rowBytes = static_cast<std::size_t>(frame.width) * 4U;
    for (int y = top; y < bottom; ++y) {
      const bool inThumb = (y >= thumbY && y < thumbY + thumbH);
      const std::uint8_t c = inThumb ? 110 : 228;
      std::uint8_t* row = frame.rgba.data() + static_cast<std::size_t>(y) * rowBytes;
      for (int x = x0; x < frame.width; ++x) {
        row[static_cast<std::size_t>(x) * 4U + 0] = c;
        row[static_cast<std::size_t>(x) * 4U + 1] = c;
        row[static_cast<std::size_t>(x) * 4U + 2] = static_cast<std::uint8_t>(inThumb ? 118 : 232);
        row[static_cast<std::size_t>(x) * 4U + 3] = 255;
      }
    }
  }

  void testFixedHeadAndFoot() {
    g_where = "fixed head and foot";
    std::mt19937 rng(101);
    constexpr int W = 320;
    constexpr int viewH = 260;
    constexpr int headH = 40;
    constexpr int footH = 32;
    constexpr int bodyViewH = viewH - headH - footH;
    const Canvas body = makePage(PageKind::TextLight, W, 900, rng);

    const auto makeFrame = [&](int bodyTop) {
      ScreencopyImage f = body.crop(bodyTop, viewH);
      Canvas c(W, viewH);
      const std::size_t rowBytes = static_cast<std::size_t>(W) * 4U;
      for (int y = 0; y < bodyViewH; ++y) {
        std::memcpy(c.rgba.data() + static_cast<std::size_t>(headH + y) * rowBytes, body.rowPtr(bodyTop + y), rowBytes);
      }
      drawChrome(c, headH, footH);
      f.rgba = std::move(c.rgba);
      return f;
    };

    PageStitcher s;
    const auto f0 = makeFrame(100);
    check(std::holds_alternative<Started>(s.add(f0)), "Started");
    const auto o1 = s.add(makeFrame(170));
    check(o1 == Outcome{Grew{.rows = 70, .at = Edge::End}}, "first down scroll with head/foot");
    check(s.headRows() == headH, std::format("headRows={} want {}", s.headRows(), headH));
    check(s.footRows() == footH, std::format("footRows={} want {}", s.footRows(), footH));
    check(s.height() == viewH + 70, "total height");

    const auto o2 = s.add(makeFrame(250));
    check(o2 == Outcome{Grew{.rows = 80, .at = Edge::End}}, "second down scroll");
    const auto o3 = s.add(makeFrame(150));
    check(o3 == Outcome{Seen{.offset = 50}}, std::format("Seen offset mismatch"));
    const auto o4 = s.add(makeFrame(50));
    check(o4 == Outcome{Grew{.rows = 50, .at = Edge::Start}}, "scroll up past start with head/foot");

    const std::size_t rowBytes = static_cast<std::size_t>(W) * 4U;
    check(s.height() == headH + (250 + bodyViewH - 50) + footH, "final height with head/foot");
    for (int y = 0; y < headH; ++y) {
      check(
          std::memcmp(s.row(y).data(), f0.rgba.data() + static_cast<std::size_t>(y) * rowBytes, rowBytes) == 0,
          "head row mismatch"
      );
    }
    for (int y = 0; y < s.bodyRows(); ++y) {
      const auto r = s.row(headH + y);
      check(
          r.size() == rowBytes && std::memcmp(r.data(), body.rowPtr(50 + y), rowBytes) == 0,
          std::format("body row {} mismatch", y)
      );
    }
    for (int y = 0; y < footH; ++y) {
      const auto r = s.row(headH + s.bodyRows() + y);
      check(
          r.size() == rowBytes
              && std::memcmp(
                     r.data(), f0.rgba.data() + static_cast<std::size_t>(headH + bodyViewH + y) * rowBytes, rowBytes
                 ) == 0,
          "foot row mismatch"
      );
    }
  }

  void testFixedSideColumn() {
    g_where = "fixed side column";
    std::mt19937 rng(102);
    constexpr int W = 400;
    constexpr int viewH = 240;
    constexpr int sidebarW = 80; // 20% of width
    const Canvas body = makePage(PageKind::TextLight, W, 800, rng);
    const auto makeFrame = [&](int top) {
      Canvas c(W, viewH);
      c.rgba = body.crop(top, viewH).rgba;
      drawChrome(c, 0, 0, sidebarW);
      return ScreencopyImage{.width = W, .height = viewH, .yInvert = false, .rgba = std::move(c.rgba)};
    };
    PageStitcher s;
    check(std::holds_alternative<Started>(s.add(makeFrame(0))), "Started");
    check(s.add(makeFrame(90)) == Outcome{Grew{.rows = 90, .at = Edge::End}}, "grow with 20% sidebar");
    check(s.add(makeFrame(180)) == Outcome{Grew{.rows = 90, .at = Edge::End}}, "second grow with 20% sidebar");
    check(s.add(makeFrame(90)) == Outcome{Seen{.offset = 90}}, "Seen with 20% sidebar");

    // By half pixels the row picked beside a shift reaches the page's end: reading past it aborts the test.
    std::mt19937 again(102);
    const Canvas tall = makePage(PageKind::TextLight, W, 1400, again);
    const auto halfFrame = [&](double top) {
      ScreencopyImage f = cropHalfPixel(tall, top, viewH);
      Canvas c(W, viewH);
      c.rgba = std::move(f.rgba);
      drawChrome(c, 0, 0, sidebarW);
      f.rgba = std::move(c.rgba);
      return f;
    };
    PageStitcher half;
    (void)half.add(halfFrame(401.0));
    for (const double top : {441.5, 482.0, 522.5}) {
      const Outcome joined = half.add(halfFrame(top));
      const auto* grew = std::get_if<Grew>(&joined);
      check(grew != nullptr && (grew->rows == 40 || grew->rows == 41), "half pixels beside a sidebar join");
    }

    PageStitcher wide;
    const auto makeWide = [&](int top) {
      ScreencopyImage f = body.crop(top, viewH);
      Canvas c(W, viewH);
      c.rgba = std::move(f.rgba);
      drawChrome(c, 0, 0, W * 2 / 5);
      f.rgba = std::move(c.rgba);
      return f;
    };
    (void)wide.add(makeWide(0));
    check(wide.add(makeWide(90)) == Outcome{Lost{}}, "Lost with 40% sidebar");
  }

  void testScrollbar() {
    g_where = "scrollbar";
    std::mt19937 rng(103);
    constexpr int W = 400;
    constexpr int viewH = 240;
    const Canvas body = makePage(PageKind::TextLight, W, 800, rng);
    const auto makeFrame = [&](int top) {
      ScreencopyImage f = body.crop(top, viewH);
      const int thumbY = (top * (viewH - 40)) / (800 - viewH);
      drawScrollbar(f, 14, 0, thumbY, 40, viewH);
      return f;
    };
    PageStitcher s;
    check(std::holds_alternative<Started>(s.add(makeFrame(0))), "Started");
    check(s.add(makeFrame(100)) == Outcome{Grew{.rows = 100, .at = Edge::End}}, "grow with scrollbar");
    check(s.add(makeFrame(200)) == Outcome{Grew{.rows = 100, .at = Edge::End}}, "second grow with scrollbar");
    check(s.add(makeFrame(200)) == Outcome{Same{}}, "Same with scrollbar");
  }

  void testBlinkingCursorAndLazyImage() {
    g_where = "blinking cursor";
    std::mt19937 rng(104);
    constexpr int W = 320;
    constexpr int viewH = 240;
    const Canvas body = makePage(PageKind::TextLight, W, 700, rng);

    ScreencopyImage f0 = body.crop(0, viewH);
    ScreencopyImage f0Cursor = f0;
    for (int y = 80; y < 98; ++y) {
      for (int x = 120; x < 123; ++x) {
        const std::size_t idx = (static_cast<std::size_t>(y) * W + x) * 4U;
        f0Cursor.rgba[idx + 0] = 0;
        f0Cursor.rgba[idx + 1] = 0;
        f0Cursor.rgba[idx + 2] = 0;
      }
    }
    PageStitcher s;
    check(std::holds_alternative<Started>(s.add(f0)), "Started");
    check(s.add(f0Cursor) == Outcome{Same{}}, "cursor blink while resting returns Same");
    check(s.add(body.crop(80, viewH)) == Outcome{Grew{.rows = 80, .at = Edge::End}}, "scroll after cursor blink");

    g_where = "change in place on a short overlap";
    Canvas changed = body;
    changed.fillRect(140, 190, 40, 12, {0, 0, 0, 255});
    PageStitcher shortOverlap;
    check(std::holds_alternative<Started>(shortOverlap.add(f0)), "Started");
    check(shortOverlap.add(changed.crop(160, viewH)) == Outcome{Lost{}}, "under half the view forgives nothing");
    check(
        shortOverlap.add(changed.crop(80, viewH)) == Outcome{Grew{.rows = 80, .at = Edge::End}},
        "over half the view forgives the change"
    );

    g_where = "lazily loaded picture newest wins";
    Canvas withPlaceholder = body;
    withPlaceholder.fillRect(40, 140, 120, 40, {210, 212, 215, 255});
    Canvas withLoaded = body;
    for (int y = 140; y < 180; ++y) {
      for (int x = 40; x < 160; ++x) {
        withLoaded.set(x, y, {static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(y), 200, 255});
      }
    }
    PageStitcher s2;
    check(std::holds_alternative<Started>(s2.add(withPlaceholder.crop(0, viewH))), "Started lazy");
    check(s2.add(withLoaded.crop(80, viewH)) == Outcome{Grew{.rows = 80, .at = Edge::End}}, "grow with lazy image");
    const auto r = s2.row(150);
    check(r[80 * 4 + 0] == 80 && r[80 * 4 + 1] == 150 && r[80 * 4 + 2] == 200, "newest pixels win on loaded image");
  }

  void testHalfPixelText() {
    g_where = "half-pixel text";
    std::mt19937 rng(105);
    constexpr int W = 320;
    constexpr int viewH = 240;
    const Canvas body = makePage(PageKind::TextLight, W, 900, rng);

    PageStitcher s;
    check(std::holds_alternative<Started>(s.add(cropHalfPixel(body, 0.0, viewH))), "Started");
    const Outcome o1 = s.add(cropHalfPixel(body, 90.5, viewH));
    const auto* g1 = std::get_if<Grew>(&o1);
    check(
        g1 != nullptr && g1->at == Edge::End && (g1->rows == 90 || g1->rows == 91),
        "90.5 fractional scroll accepted within rounding pixel"
    );

    const Outcome o2 = s.add(cropHalfPixel(body, 180.25, viewH));
    const auto* g2 = std::get_if<Grew>(&o2);
    check(
        g2 != nullptr && g2->at == Edge::End && g2->rows >= 89 && g2->rows <= 91,
        "180.25 fractional scroll accepted within rounding pixel"
    );

    // Re-hinted integer shift: slight edge perturbation on every vertical edge.
    PageStitcher s2;
    ScreencopyImage f0 = body.crop(0, viewH);
    ScreencopyImage f1 = body.crop(90, viewH);
    for (int y = 0; y < viewH; ++y) {
      for (int x = 1; x < W - 1; ++x) {
        const std::size_t idx = (static_cast<std::size_t>(y) * W + x) * 4U;
        const std::size_t prev = (static_cast<std::size_t>(y) * W + x - 1) * 4U;
        if (std::abs(static_cast<int>(f1.rgba[idx]) - static_cast<int>(f1.rgba[prev])) > 40) {
          const int adj = (f1.rgba[idx] > 128) ? -10 : 10;
          for (int c = 0; c < 3; ++c) {
            f1.rgba[idx + c] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(f1.rgba[idx + c]) + adj, 0, 255));
          }
        }
      }
    }
    check(std::holds_alternative<Started>(s2.add(f0)), "Started re-hinted");
    check(s2.add(f1) == Outcome{Grew{.rows = 90, .at = Edge::End}}, "re-hinted integer scroll accepted exactly");
  }

  void testTwoColumnsScrollingApart() {
    g_where = "two columns scrolling apart";
    std::mt19937 rng(106);
    constexpr int W = 400;
    constexpr int viewH = 240;
    const Canvas left = makePage(PageKind::TextLight, W, 800, rng);
    const Canvas right = makePage(PageKind::TextLight, W, 800, rng);

    const auto composeSplit = [&](int splitX, int leftTop, int rightTop) {
      ScreencopyImage out{
          .width = W, .height = viewH, .yInvert = false, .rgba = std::vector<std::uint8_t>(W * viewH * 4)
      };
      for (int y = 0; y < viewH; ++y) {
        std::uint8_t* dst = out.rgba.data() + static_cast<std::size_t>(y) * W * 4U;
        std::memcpy(dst, left.rowPtr(leftTop + y), static_cast<std::size_t>(splitX) * 4U);
        std::memcpy(
            dst + static_cast<std::size_t>(splitX) * 4U, right.rowPtr(rightTop + y),
            static_cast<std::size_t>(W - splitX) * 4U
        );
      }
      return out;
    };

    for (const auto& [splitX, rTop] : {std::pair{200, 0}, std::pair{200, 40}, std::pair{280, 0}, std::pair{320, 40}}) {
      PageStitcher s;
      check(std::holds_alternative<Started>(s.add(composeSplit(splitX, 0, 0))), "Started split");
      const auto before = snapshotPage(s);
      const Outcome out = s.add(composeSplit(splitX, 90, rTop));
      check(std::holds_alternative<Lost>(out), std::format("split {} with rightTop={} must return Lost", splitX, rTop));
      check(snapshotPage(s) == before, "Lost on split left page changed");
    }
  }

  void testEqualTableWithCursor() {
    g_where = "equal table rows with blinking cursor";
    std::mt19937 rng(107);
    constexpr int W = 320;
    constexpr int viewH = 240;
    const Canvas table = makePage(PageKind::EqualTable, W, 800, rng);
    ScreencopyImage f0 = table.crop(0, viewH);
    ScreencopyImage f1 = table.crop(24 * 2 + 10, viewH);
    for (int y = 100; y < 114; ++y) {
      for (int x = 80; x < 82; ++x) {
        const std::size_t idx = (static_cast<std::size_t>(y) * W + x) * 4U;
        f0.rgba[idx] = 0;
        f0.rgba[idx + 1] = 0;
        f0.rgba[idx + 2] = 0;
        f1.rgba[idx] = 0;
        f1.rgba[idx + 1] = 0;
        f1.rgba[idx + 2] = 0;
      }
    }
    PageStitcher s;
    check(std::holds_alternative<Started>(s.add(f0)), "Started");
    const Outcome out = s.add(f1);
    check(
        std::holds_alternative<Lost>(out) || std::holds_alternative<Same>(out),
        "equal table with cursor must never guess a shift"
    );
  }

  void testEndMidStepWindowCloseAndOtherSizes() {
    g_where = "page end mid-step";
    std::mt19937 rng(108);
    constexpr int W = 320;
    constexpr int viewH = 240;
    const Canvas body = makePage(PageKind::TextLight, W, 600, rng);
    PageStitcher s;
    check(std::holds_alternative<Started>(s.add(body.crop(0, viewH))), "Started");
    check(s.add(body.crop(180, viewH)) == Outcome{Grew{.rows = 180, .at = Edge::End}}, "full step");
    check(s.add(body.crop(253, viewH)) == Outcome{Grew{.rows = 73, .at = Edge::End}}, "partial step of 73");
    check(s.add(body.crop(253, viewH)) == Outcome{Same{}}, "at page end");

    g_where = "window closes or moves";
    const auto before = snapshotPage(s);
    const Canvas other = makePage(PageKind::TextLight, W, viewH, rng);
    check(s.add(other.crop(0, viewH)) == Outcome{Lost{}}, "closed/replaced window returns Lost");
    ScreencopyImage shiftedX = body.crop(260, viewH);
    const std::size_t rowBytes = static_cast<std::size_t>(W) * 4U;
    for (int y = 0; y < viewH; ++y) {
      std::uint8_t* row = shiftedX.rgba.data() + static_cast<std::size_t>(y) * rowBytes;
      std::memmove(row + 48, row, rowBytes - 48);
      std::memset(row, 255, 48);
    }
    check(s.add(shiftedX) == Outcome{Lost{}}, "horizontally moved window returns Lost");
    check(snapshotPage(s) == before, "page unchanged after Lost");

    g_where = "picture of another size and invalid frame";
    check(s.add(Canvas(W + 16, viewH).crop(0, viewH)) == Outcome{Lost{}}, "different width");
    check(s.add(Canvas(W, viewH + 16).crop(0, viewH + 16)) == Outcome{Lost{}}, "different height");
    check(
        s.add(ScreencopyImage{.width = W, .height = viewH, .yInvert = false, .rgba = {}}) == Outcome{Lost{}},
        "truncated buffer"
    );
    check(snapshotPage(s) == before, "page unchanged after wrong-size frames");
    check(
        s.add(body.crop(320, viewH)) == Outcome{Grew{.rows = 67, .at = Edge::End}}, "goes on after wrong-size frames"
    );
  }

  void testFastScrollAndRecovery() {
    g_where = "fast scroll and recovery";
    std::mt19937 rng(109);
    constexpr int W = 320;
    constexpr int viewH = 240;
    const Canvas body = makePage(PageKind::TextLight, W, 900, rng);
    PageStitcher s;
    check(std::holds_alternative<Started>(s.add(body.crop(0, viewH))), "Started");
    const auto before = snapshotPage(s);
    check(s.add(body.crop(320, viewH)) == Outcome{Lost{}}, "fast jump with no overlap returns Lost");
    check(snapshotPage(s) == before, "unchanged after fast jump");
    check(s.add(body.crop(160, viewH)) == Outcome{Grew{.rows = 160, .at = Edge::End}}, "recovers on overlap");
    check(pageEqualsSource(s, body, 0), "exact after recovery");
  }

  void testNoCopyBlocksAndLimits() {
    g_where = "no-copy block growth";
    std::mt19937 rng(110);
    constexpr int W = 64;
    constexpr int viewH = 140;
    const Canvas body = makePage(PageKind::TextLight, W, 900, rng);
    PageStitcher s;
    check(std::holds_alternative<Started>(s.add(body.crop(300, viewH))), "Started");
    const std::uint8_t* ptrAt300 = s.row(0).data();
    const std::uint8_t* ptrAt370 = s.row(70).data();
    check(s.add(body.crop(390, viewH)) == Outcome{Grew{.rows = 90, .at = Edge::End}}, "grow end across blocks");
    check(s.add(body.crop(480, viewH)) == Outcome{Grew{.rows = 90, .at = Edge::End}}, "grow end across more blocks");
    check(s.row(0).data() == ptrAt300 && s.row(70).data() == ptrAt370, "existing rows copied on End growth");
    check(s.add(body.crop(200, viewH)) == Outcome{Grew{.rows = 100, .at = Edge::Start}}, "grow start across blocks");
    check(s.row(100).data() == ptrAt300 && s.row(170).data() == ptrAt370, "existing rows copied on Start growth");
    check(s.blockCount() >= 3, "expected multiple blocks");

    g_where = "kMaxRows exact limit";
    const int narrowW = 16;
    const int narrowView = 120;
    const Canvas tall = makePage(PageKind::PhotoNoise, narrowW, kMaxRows + 200, rng);
    PageStitcher sRows;
    check(std::holds_alternative<Started>(sRows.add(tall.crop(0, narrowView))), "Started tall");
    int pos = 0;
    while (pos + 90 + narrowView <= kMaxRows) {
      pos += 90;
      const auto o = sRows.add(tall.crop(pos, narrowView));
      check(o == Outcome{Grew{.rows = 90, .at = Edge::End}}, "grow tall");
    }
    const int rem = kMaxRows - (pos + narrowView);
    if (rem > 0) {
      pos += rem;
      check(
          sRows.add(tall.crop(pos, narrowView)) == Outcome{Grew{.rows = rem, .at = Edge::End}}, "grow to exact kMaxRows"
      );
    }
    check(sRows.height() == kMaxRows, "height reached kMaxRows");
    const auto beforeFull = snapshotPage(sRows);
    check(sRows.add(tall.crop(pos + 1, narrowView)) == Outcome{Full{}}, "1 row over kMaxRows returns Full");
    check(snapshotPage(sRows) == beforeFull, "Full left page unchanged");

    g_where = "maxPixels limit";
    PageStitcher sPx({.maxRows = kMaxRows, .maxPixels = 64LL * 200LL});
    const Canvas pxPage = makePage(PageKind::TextLight, 64, 400, rng);
    check(std::holds_alternative<Started>(sPx.add(pxPage.crop(0, 140))), "Started px");
    check(sPx.add(pxPage.crop(70, 140)) == Outcome{Full{}}, "over maxPixels returns Full");
    check(sPx.height() == 140, "height unchanged after pixel Full");
    check(sPx.add(pxPage.crop(60, 140)) == Outcome{Grew{.rows = 60, .at = Edge::End}}, "exact maxPixels fits");
  }

  void testBgraAndYInvert() {
    g_where = "BGRA and yInvert";
    std::mt19937 rng(111);
    constexpr int W = 240;
    constexpr int viewH = 180;
    const Canvas body = makePage(PageKind::TextLight, W, 600, rng);
    ScreencopyImage f0 = body.crop(0, viewH);
    ScreencopyImage f1 = body.crop(80, viewH);
    swapRB(f0);
    swapRB(f1);
    PageStitcher sBgra;
    check(std::holds_alternative<Started>(sBgra.add(f0)), "BGRA Started");
    check(sBgra.add(f1) == Outcome{Grew{.rows = 80, .at = Edge::End}}, "BGRA Grew");
    ScreencopyImage want = body.crop(0, viewH + 80);
    swapRB(want);
    check(sBgra.image().rgba == want.rgba, "BGRA exact output");

    ScreencopyImage y0 = body.crop(0, viewH);
    ScreencopyImage y1 = body.crop(80, viewH);
    flipY(y0);
    flipY(y1);
    PageStitcher sFlip;
    check(std::holds_alternative<Started>(sFlip.add(y0)), "yInvert Started");
    check(sFlip.add(y1) == Outcome{Grew{.rows = 80, .at = Edge::End}}, "yInvert Grew");
    check(pageEqualsSource(sFlip, body, 0), "yInvert produces upright exact page");
  }

  // A later part of the page is a copy of an earlier one but for a label and a state, and the state then changes in
  // place to the earlier one: the earlier part now fits the picture better than the true position does.
  void testNearCopyAndChangeInPlace() {
    g_where = "near copy of an earlier part, changed in place";
    std::mt19937 rng(108);
    constexpr int W = 320;
    constexpr std::array<std::uint8_t, 4> dark{20, 20, 20, 255};
    constexpr std::array<std::uint8_t, 4> grey{150, 150, 150, 255};
    Canvas page = makePage(PageKind::TextLight, W, 700, rng);
    std::memcpy(page.rgba.data() + 340UL * W * 4UL, page.rowPtr(40), 200UL * W * 4UL);
    for (const auto& [top, colour] : {std::pair{40, dark}, std::pair{340, grey}}) {
      page.fillRect(200, top + 60, 40, 16, colour); // label
      page.fillRect(40, top + 130, 60, 16, colour); // state
    }
    PageStitcher s;
    check(std::holds_alternative<Started>(s.add(page.crop(0, 200))), "Started");
    for (const int top : {100, 200, 300}) {
      check(std::holds_alternative<Grew>(s.add(page.crop(top, 200))), "Grew");
    }
    const std::vector<std::uint8_t> before = snapshotPage(s);
    Canvas changed = page;
    changed.fillRect(40, 340 + 130, 60, 16, dark);
    check(s.add(changed.crop(340, 200)) == Outcome{Lost{}}, "two parts fit, so Lost");
    check(snapshotPage(s) == before, "page unchanged");
  }

  // A header or footer that is not there on the first picture and shows up once the page moves.
  void testLateBars() {
    std::mt19937 rng(109);
    constexpr int W = 320;
    constexpr int viewH = 300;
    const Canvas page = makePage(PageKind::TextLight, W, 1500, rng);
    for (const bool header : {true, false}) {
      for (const bool down : {true, false}) {
        for (const int barH : {12, 32}) {
          for (const int step : {20, 60}) {
            g_where = std::format(
                "late {} of {} rows, scrolling {} by {}", header ? "header" : "footer", barH, down ? "down" : "up", step
            );
            const Canvas bar = makePage(PageKind::PhotoNoise, W, barH, rng);
            PageStitcher s;
            const int start = down ? 0 : 900;
            int top = start;
            (void)s.add(page.crop(top, viewH));
            int grown = 0;
            for (int i = 0; i < 8; ++i) {
              top += down ? step : -step;
              ScreencopyImage frame = page.crop(top, viewH);
              const std::size_t at = header ? 0U : static_cast<std::size_t>(viewH - barH) * W * 4U;
              std::memcpy(frame.rgba.data() + at, bar.rgba.data(), bar.rgba.size());
              grown += std::holds_alternative<Grew>(s.add(frame)) ? 1 : 0;

              // Scrolling down the body begins with the source, scrolling up it ends where the first picture ended.
              const int from = down ? s.headRows() : start + viewH - s.footRows() - s.bodyRows();
              // A bar at the edge that new rows come in by cannot be told from the page on its first picture: that one
              // only has to leave the rows that were already there.
              const bool firstAtFarEdge = i == 0 && header != down;
              int wrong = 0;
              for (int y = 0; y < s.bodyRows(); ++y) {
                if (firstAtFarEdge && (from + y < start || from + y >= start + viewH)) {
                  continue;
                }
                wrong += std::memcmp(s.row(s.headRows() + y).data(), page.rowPtr(from + y), W * 4UL) != 0 ? 1 : 0;
              }
              check(wrong == 0, std::format("{} body rows unlike the source after picture {}", wrong, i + 1));
            }
            check(grown >= 6, std::format("grew {} times in 8 pictures", grown));
            const int shown = down ? s.headRows() + s.bodyRows() : start + viewH - s.footRows() - s.bodyRows();
            check(down ? shown >= top + viewH - barH : shown <= top + barH, "the page reaches the bar");
          }
        }
      }
    }
  }

  // A strip of one colour shows nothing to recognise it by, and the page still has to be right.
  void testPlainStrip() {
    constexpr int W = 160;
    constexpr int viewH = 200;
    for (const PageKind kind : {PageKind::TextLight, PageKind::TextDark}) {
      std::mt19937 rng(977);
      const Canvas page = makePage(kind, W, 1400, rng);
      const std::uint8_t* paper = page.rowPtr(0);
      const std::array<std::array<std::uint8_t, 4>, 2> colours{
          {{paper[0], paper[1], paper[2], 255}, {255, 255, 255, 255}}
      };
      for (int variant = 0; variant < 48; ++variant) {
        const bool header = variant % 2 == 0;
        const bool down = (variant / 2) % 2 == 0;
        const auto colour = colours[static_cast<std::size_t>((variant / 4) % 2)];
        const int barH = (variant / 8) % 2 == 0 ? 4 : 32;
        const int step = std::array{7, 33, 97}[static_cast<std::size_t>(variant / 16)];
        g_where = std::format(
            "plain {} of {} rows, colour {}, scrolling {} by {}", header ? "header" : "footer", barH, colour[0],
            down ? "down" : "up", step
        );
        const Canvas bar(W, barH, colour);
        PageStitcher s;
        const int start = down ? 0 : 1100;
        int top = start;
        (void)s.add(page.crop(top, viewH));
        for (int i = 0; i < 10; ++i) {
          top += down ? step : -step;
          ScreencopyImage frame = page.crop(top, viewH);
          const std::size_t at = header ? 0U : static_cast<std::size_t>(viewH - barH) * W * 4U;
          std::memcpy(frame.rgba.data() + at, bar.rgba.data(), bar.rgba.size());
          (void)s.add(frame);

          // Where the strip is at the edge that new rows come in by, the page may end with it until later pictures
          // show what it covered.
          const bool farEdge = header != down;
          if (farEdge && i < 9) {
            continue;
          }
          const int from = down ? s.headRows() : start + viewH - s.footRows() - s.bodyRows();
          const int first = farEdge && !down ? barH : 0;
          const int end = s.bodyRows() - (farEdge && down ? barH : 0);
          int wrong = 0;
          for (int y = first; y < end; ++y) {
            wrong += std::memcmp(s.row(s.headRows() + y).data(), page.rowPtr(from + y), W * 4UL) != 0 ? 1 : 0;
          }
          check(wrong == 0, std::format("{} body rows unlike the source after picture {}", wrong, i + 1));
        }
      }
    }
  }

  // Errors of several joins add up over a long scroll, so what is bounded is what one half-pixel join adds.
  void testHalfPixelDrift() {
    g_where = "half-pixel drift";
    constexpr int W = 128;
    constexpr int viewH = 160;
    int joins = 0;
    for (unsigned seed = 1; seed <= 24; ++seed) {
      std::mt19937 rng(seed * 2246822519U);
      const Canvas page = makePage(PageKind::TextLight, W, viewH * 12, rng);
      PageStitcher s;
      (void)s.add(page.crop(0, viewH));
      int halves = 0;   // the true scroll distance in half rows
      double off = 0.0; // the page's height less the source rows it stands for
      while (true) {
        halves += std::uniform_int_distribution<int>(1, viewH)(rng);
        const double top = halves / 2.0;
        if (top + viewH + 1 >= page.height) {
          break;
        }
        const Outcome o = s.add(halves % 2 != 0 ? cropHalfPixel(page, top, viewH) : page.crop(halves / 2, viewH));
        if (std::holds_alternative<Grew>(o)) {
          const double now = s.height() - (top + viewH);
          check(
              std::abs(now - off) <= 0.5,
              std::format("seed {}: the join at {} moves the page end by {} rows", seed, top, now - off)
          );
          off = now;
          ++joins;
        } else if (!std::holds_alternative<Same>(o)) {
          break;
        }
      }
    }
    check(joins >= 500, std::format("only {} joins", joins));
  }

  // A stitcher that always answers Lost passes every safety check, so steady scrolling has to get through.
  void testJoinRate() {
    const std::array<std::pair<PageKind, std::string_view>, 5> kinds{{
        {PageKind::TextLight, "light text"},
        {PageKind::TextDark, "dark text"},
        {PageKind::PhotoNoise, "photo"},
        {PageKind::Gradient, "gradient"},
        {PageKind::TextWithRepeatingBand, "text with a repeating band"},
    }};
    for (const auto& [kind, name] : kinds) {
      g_where = std::format("join rate, {}", name);
      int scrolls = 0;
      int joined = 0;
      for (unsigned seed = 1; seed <= 9; ++seed) {
        std::mt19937 rng(seed * 7919U);
        const int width = std::array{128, 320, 480}[seed % 3U];
        constexpr int viewH = 200;
        const Canvas page = makePage(kind, width, viewH * 5, rng);
        PageStitcher s;
        (void)s.add(page.crop(0, viewH));
        int top = 0;
        while (top + viewH < page.height) {
          const int step = std::uniform_int_distribution<int>(1, viewH * 3 / 4)(rng);
          top = std::min(top + step, page.height - viewH);
          ++scrolls;
          if (std::holds_alternative<Grew>(s.add(page.crop(top, viewH)))) {
            ++joined;
          } else {
            s.reset();
            (void)s.add(page.crop(top, viewH));
          }
        }
      }
      check(joined * 100 >= scrolls * 95, std::format("{} of {} scrolls joined", joined, scrolls));
    }
  }

  void testRepeatAndBlank() {
    g_where = "blank paper and equal table";
    std::mt19937 rng(112);
    const Canvas blank = makePage(PageKind::BlankPaper, 240, 600, rng);
    PageStitcher sb;
    check(std::holds_alternative<Started>(sb.add(blank.crop(0, 180))), "blank Started");
    check(sb.add(blank.crop(90, 180)) == Outcome{Same{}}, "blank returns Same");

    const Canvas table = makePage(PageKind::EqualTable, 240, 600, rng);
    PageStitcher st;
    check(std::holds_alternative<Started>(st.add(table.crop(0, 180))), "table Started");
    const Outcome out = st.add(table.crop(13, 180));
    check(out == Outcome{Lost{}}, "non-multiple shift on equal table returns Lost");
    check(st.height() == 180, "table unchanged after Lost");
  }

  // A number in 5x7 figures, each of their pixels `wide` columns and 2 rows, 2 columns between the figures.
  void drawNumber(Canvas& c, int x, int y, int value, int figures, int wide = 2) {
    constexpr std::array<std::array<std::uint8_t, 7>, 10> kFigures{{
        {14, 17, 19, 21, 25, 17, 14},
        {4, 12, 4, 4, 4, 4, 14},
        {14, 17, 1, 2, 4, 8, 31},
        {31, 2, 4, 2, 1, 17, 14},
        {2, 6, 10, 18, 31, 2, 2},
        {31, 16, 30, 1, 1, 17, 14},
        {6, 8, 16, 30, 17, 17, 14},
        {31, 1, 2, 4, 8, 8, 8},
        {14, 17, 17, 14, 17, 17, 14},
        {14, 17, 17, 15, 1, 2, 12},
    }};
    for (int f = figures - 1; f >= 0; --f, value /= 10) {
      const auto& figure = kFigures[static_cast<std::size_t>(value % 10)];
      for (int row = 0; row < 7; ++row) {
        for (int column = 0; column < 5; ++column) {
          if ((figure[static_cast<std::size_t>(row)] >> (4 - column) & 1) != 0) {
            c.fillRect(x + f * (5 * wide + 2) + column * wide, y + row * 2, wide, 2, {20, 20, 20, 255});
          }
        }
      }
    }
  }

  // Lines that all hold the same words and differ only in numbers: a log with a line number and another one on each
  // line, or a ruled table with one narrow column of numbers.
  Canvas numberedPage(int width, int height, int lineH, bool table) {
    Canvas page(width, height);
    for (int i = 0; i * lineH < height; ++i) {
      const int y = i * lineH;
      std::mt19937 words(91);
      drawNumber(page, 40, y + 2, table ? i * 7919 : i + 1, 4);
      drawTextLine(page, words, y + 2, 14, 180, 30, {30, 30, 30, 255});
      if (table) {
        page.fillRect(0, y + lineH - 1, width, 1, {190, 190, 190, 255});
      } else {
        drawNumber(page, 420, y + 2, i * 7919, 5);
      }
    }
    return page;
  }

  // Every picture of a scroll down joins at the true distance.
  void expectJoins(const Canvas& page, int viewH, int step, const std::function<void(ScreencopyImage&, int)>& paint) {
    PageStitcher s;
    ScreencopyImage first = page.crop(0, viewH);
    paint(first, 0);
    check(std::holds_alternative<Started>(s.add(first)), "Started");
    for (int i = 1; i <= 6; ++i) {
      ScreencopyImage next = page.crop(i * step, viewH);
      paint(next, i);
      const Outcome out = s.add(next);
      check(out == Outcome{Grew{.rows = step, .at = Edge::End}}, std::format("picture {} joins", i));
    }
  }

  void testNumberedLines() {
    constexpr int W = 600;
    constexpr int viewH = 400;
    const auto asIs = [](ScreencopyImage&, int) {};
    // A caret that blinks, and a mark that changes where it stands.
    const auto caret = [](ScreencopyImage& f, int i) {
      for (int y = 210; i % 2 != 0 && y < 224; ++y) {
        std::memset(f.rgba.data() + (static_cast<std::size_t>(y) * W + 300) * 4U, 0, 8);
      }
    };
    const auto mark = [](ScreencopyImage& f, int i) {
      for (int y = 100; y < 108; ++y) {
        std::memset(f.rgba.data() + (static_cast<std::size_t>(y) * W + 500) * 4U, i * 30, 40 * 4);
      }
    };
    for (const auto& [name, lineH, table] : {
             std::tuple{"log of 80-row lines", 80, false},
             std::tuple{"log", 24, false},
             std::tuple{"table with one narrow number column", 24, true},
         }) {
      const Canvas page = numberedPage(W, 1400, lineH, table);
      // A scroll by whole lines, 72 or 80 rows, leaves the words that every line holds where they were.
      for (const int step : {72, 80, 100, 37}) {
        g_where = std::format("numbered {}, scrolled by {}", name, step);
        expectJoins(page, viewH, step, asIs);
        g_where = std::format("numbered {}, scrolled by {}, with a caret", name, step);
        expectJoins(page, viewH, step, caret);
        g_where = std::format("numbered {}, scrolled by {}, with a change in place", name, step);
        expectJoins(page, viewH, step, mark);
      }

      g_where = std::format("numbered {}, scrolled by half pixels", name);
      PageStitcher s;
      check(std::holds_alternative<Started>(s.add(cropHalfPixel(page, 0.0, viewH))), "Started");
      double off = 0.0; // the page's height less the source rows it stands for
      for (int i = 1; i <= 6; ++i) {
        const double top = i * 80.5;
        const Outcome out = s.add(cropHalfPixel(page, top, viewH));
        check(std::holds_alternative<Grew>(out), std::format("picture {} joins", i));
        const double now = s.height() - (top + viewH);
        check(std::abs(now - off) <= 0.5, std::format("picture {} at the true place", i));
        off = now;
      }
    }
  }

  // Things that change in place over the view: two carets, a spinner, a scrollbar's thumb and a clock in a corner.
  enum Element : unsigned { kCaret = 1, kSecondCaret = 2, kSpinner = 4, kThumb = 8, kClock = 16 };

  // Draws those of `shown`; `phase` sets where the spinner and the thumb are and what the clock says.
  void drawElements(ScreencopyImage& frame, unsigned shown, int phase) {
    Canvas c(1, 1);
    c.width = frame.width;
    c.height = frame.height;
    c.rgba = std::move(frame.rgba);
    const std::array<std::uint8_t, 4> ink{30, 90, 200, 255};
    if ((shown & kCaret) != 0) {
      c.fillRect(c.width * 2 / 5, c.height / 4, 2, 14, ink);
    }
    if ((shown & kSecondCaret) != 0) {
      c.fillRect(c.width * 3 / 5, c.height * 2 / 3, 2, 14, ink);
    }
    if ((shown & kSpinner) != 0) {
      const int side = std::min(24, c.width / 20);
      const int x = c.width / 2 + (phase % 2) * side / 2;
      c.fillRect(x, c.height / 2 + (phase / 2 % 2) * side / 2, side / 2, side / 2, ink);
      c.fillRect(x, c.height / 2, side, 2, ink);
    }
    if ((shown & kThumb) != 0) {
      c.fillRect(c.width - 8, (phase * 17) % std::max(1, c.height - 40), 6, 40, {120, 120, 120, 255});
    }
    if ((shown & kClock) != 0) {
      drawNumber(c, c.width - 14 * 2 - 2, 2, phase, 2);
    }
    frame.rgba = std::move(c.rgba);
  }

  // A ruled table of equal cells with one column of numbers, `number` of line i on line i.
  Canvas columnTable(int width, int height, int lineH, int figures, int wide, const std::function<int(int)>& number) {
    Canvas page(width, height);
    for (int i = 0; i * lineH < height; ++i) {
      const int y = i * lineH;
      std::mt19937 words(91);
      drawNumber(page, 40, y + 2, number(i), figures, wide);
      drawTextLine(page, words, y + 2, std::min(14, lineH - 4), 110, width / 3, {30, 30, 30, 255});
      page.fillRect(0, y + lineH - 1, width, 1, {190, 190, 190, 255});
    }
    return page;
  }

  // A move that changes only a narrow column may join nothing, but it never passes for a view that rests.
  void testNarrowNumberColumn() {
    constexpr int viewH = 400;
    for (const int width : {600, 1600}) {
      for (const bool consecutive : {true, false}) {
        const Canvas page =
            columnTable(width, 2000, 24, 4, 2, [&](int i) { return consecutive ? 1000 + i : i * 7919; });
        const std::string_view numbers = consecutive ? "consecutive" : "scattered";
        for (const int step : {24, 72, 80, 100, 37, 160, 240}) {
          g_where = std::format("{} wide table with {} numbers, scrolled by {}", width, numbers, step);
          PageStitcher s;
          (void)s.add(page.crop(0, viewH));
          const Outcome out = s.add(page.crop(step, viewH));
          const bool joined = out == Outcome{Grew{.rows = step, .at = Edge::End}};
          check(joined || out == Outcome{Same{.changed = true}} || out == Outcome{Lost{}}, "a true join or a word");
          check(s.height() == viewH + (joined ? step : 0), "page height");
        }
      }
    }
  }

  // What changes in a view that rests is told once: the picture that brings it, not those that show it again.
  void testChangedInPlace() {
    g_where = "changed in place";
    std::mt19937 rng(113);
    const Canvas page = makePage(PageKind::TextLight, 320, 900, rng);
    PageStitcher s;
    (void)s.add(page.crop(0, 300));
    check(s.add(page.crop(0, 300)) == Outcome{Same{}}, "as before");
    ScreencopyImage playing = page.crop(0, 300);
    for (std::size_t y = 100; y < 104; ++y) {
      std::memset(playing.rgba.data() + (y * 320U + 80U) * 4U, 90, 40U * 4U);
    }
    check(s.add(playing) == Outcome{Same{.changed = true}}, "a picture that changed");
    check(s.add(playing) == Outcome{Same{}}, "the same picture again");
  }

  // Equal rows cannot tell how far they moved, and nothing that changes in place over them may seem to.
  void testChangesOverEqualRows() {
    constexpr int viewH = 400;
    for (const int width : {600, 1600}) {
      const Canvas page = columnTable(width, 1400, 24, 4, 2, [](int) { return 7; });
      for (const unsigned elements :
           {unsigned{kSpinner}, unsigned{kCaret}, kCaret | kSecondCaret, unsigned{kThumb}, unsigned{kClock},
            kCaret | kSpinner | kThumb | kClock}) {
        for (const int step : {0, 24, 240, 13}) {
          for (const auto& [before, after] : {std::pair{elements, 0U}, {0U, elements}, {elements, elements}}) {
            g_where = std::format("{} wide equal rows, elements {} to {}, scrolled by {}", width, before, after, step);
            PageStitcher s;
            ScreencopyImage first = page.crop(0, viewH);
            drawElements(first, before, 1);
            ScreencopyImage next = page.crop(step, viewH);
            drawElements(next, after, 2);
            (void)s.add(first);
            const Outcome out = s.add(next);
            check(std::holds_alternative<Same>(out) || std::holds_alternative<Lost>(out), "no join");
            check(s.height() == viewH, "page unchanged");
          }
        }
      }
    }
  }

  // The row of `source` at which the page lies as one piece, leaving out the columns that drawElements draws in; -1
  // when it is no piece of the source.
  int rowInSource(const PageStitcher& s, const Canvas& source) {
    const std::vector<std::uint8_t> page = snapshotPage(s);
    const int w = source.width;
    const std::array<std::pair<int, int>, 4> compared{{
        {0, w * 2 / 5},
        {w * 2 / 5 + 2, w / 2},
        {w / 2 + 40, w * 3 / 5},
        {w * 3 / 5 + 2, w - 30},
    }};
    const std::size_t rowBytes = static_cast<std::size_t>(w) * 4U;
    for (int at = 0; at + s.height() <= source.height; ++at) {
      const auto row = [&](int y) {
        const std::size_t mine = static_cast<std::size_t>(y) * rowBytes;
        const std::size_t theirs = static_cast<std::size_t>(at + y) * rowBytes;
        return std::ranges::all_of(compared, [&](const auto& columns) {
          const auto from = static_cast<std::size_t>(columns.first) * 4U;
          const auto size = static_cast<std::size_t>(columns.second - columns.first) * 4U;
          return std::memcmp(page.data() + mine + from, source.rgba.data() + theirs + from, size) == 0;
        });
      };
      int y = 0;
      while (y < s.height() && row(y)) {
        ++y;
      }
      if (y == s.height()) {
        return at;
      }
    }
    return -1;
  }

  // Ruled tables whose lines differ in one column of numbers, scrolled by whole lines and otherwise, with things that
  // change in place. A seed draws the page and the path; these paths lose the view and once joined wrongly after.
  void testNumberPages() {
    for (const unsigned seed : {769U, 857U, 2008U, 7912U, 8566U, 15067U}) {
      std::mt19937 rng(seed * 2246822519U);
      const auto pick = [&](int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); };
      const int width = pick(0, 2) == 0 ? 1600 : 600;
      const int viewH = pick(120, 600);
      const int lineH = std::array{18, 20, 24, 32}[static_cast<std::size_t>(pick(0, 3))];
      const int wide = pick(1, 2);
      const int numbering = pick(0, 4); // below 2 consecutive, above scattered
      const int first = pick(0, 8000);
      const Canvas page = columnTable(width, viewH + pick(250, 900), lineH, 4, wide, [&](int i) {
        return numbering < 2 ? first + i : (first + i) * 7919;
      });
      const unsigned elements = pick(0, 1) == 0 ? 0U : static_cast<unsigned>(pick(1, 31));

      const int maxY = page.height - viewH;
      int y = pick(0, maxY);
      PageStitcher s;
      for (int step = 0; step < 24; ++step) {
        if (step > 0) {
          const int roll = pick(0, 9);
          const int lines = pick(1, std::max(1, (viewH - 50) / lineH)) * lineH;
          const int rows = roll <= 3 ? lines : roll <= 7 ? pick(1, viewH - 50) : roll == 8 ? viewH + pick(1, 200) : 0;
          y = std::clamp(y + (pick(0, 3) == 0 ? -rows : rows), 0, maxY);
        }
        g_where = std::format("number page {}, picture {}", seed, step);
        ScreencopyImage frame = page.crop(y, viewH);
        const int phase = pick(0, 99);
        drawElements(frame, elements == 0 ? 0U : elements & static_cast<unsigned>(pick(0, 31)), phase);
        const Outcome out = s.add(frame);
        const int at = rowInSource(s, page);
        const auto* seen = std::get_if<Seen>(&out);
        const bool right = at >= 0 && (seen == nullptr || y == at + seen->offset);
        check(right, "the page is a piece of the table, and the view is where it says");
        if (!right) {
          break;
        }
      }
    }
  }

  void testEqualRows() {
    constexpr int W = 600;
    constexpr int viewH = 400;
    Canvas same(W, 1400);
    for (int y = 0; y < same.height; y += 24) {
      std::mt19937 words(91);
      drawNumber(same, 40, y + 2, 7, 4);
      drawTextLine(same, words, y + 2, 14, 110, 40, {30, 30, 30, 255});
    }
    for (const int step : {72, 80, 100}) {
      g_where = std::format("equal rows, scrolled by {}", step);
      PageStitcher s;
      (void)s.add(same.crop(0, viewH));
      const Outcome out = s.add(same.crop(step, viewH));
      check(out == Outcome{Lost{}} || out == Outcome{Same{}}, "never a guess");
      check(s.height() == viewH, "page unchanged");
    }

    // A log whose 15 lines come round again: the pictures are alike for a scroll of d and of d + 360 rows, and the
    // longer one leaves fewer rows in common than a match is searched on.
    const Canvas lines = numberedPage(W, 360, 24, false);
    Canvas looping(W, 1400);
    const std::size_t rowBytes = static_cast<std::size_t>(W) * 4U;
    for (int y = 0; y < looping.height; ++y) {
      std::memcpy(looping.rgba.data() + static_cast<std::size_t>(y) * rowBytes, lines.rowPtr(y % 360), rowBytes);
    }
    for (const int step : {4, 8}) {
      g_where = std::format("a log that comes round again, scrolled by {}", step);
      PageStitcher s;
      (void)s.add(looping.crop(0, viewH));
      check(s.add(looping.crop(step, viewH)) == Outcome{Lost{}}, "Lost");
      check(s.height() == viewH, "page unchanged");
    }
  }

  void runBench() {
    constexpr int W = 1600;
    constexpr int viewH = 1200;
    constexpr int totalH = 9200;
    std::mt19937 rng(777);
    const Canvas page = makePage(PageKind::TextLight, W, totalH, rng);

    const auto summarize = [](std::string_view label, std::vector<double>& ms) {
      std::ranges::sort(ms);
      std::println(
          "bench {:<26} n={} thread cpu median={:.3f} ms  p99={:.3f} ms  worst={:.3f} ms", label, ms.size(),
          ms[ms.size() / 2], ms[(ms.size() * 99) / 100], ms.back()
      );
    };
    // Thread CPU time, so that other work on the machine does not count.
    const auto cpuMs = [] {
      timespec now{};
      clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
      return static_cast<double>(now.tv_sec) * 1e3 + static_cast<double>(now.tv_nsec) * 1e-6;
    };
    const auto timed = [&](PageStitcher& s, const ScreencopyImage& f, std::vector<double>& ms) {
      const double before = cpuMs();
      const Outcome outcome = s.add(f);
      ms.push_back(cpuMs() - before);
      return outcome;
    };
    constexpr int passes = 3;

    // Exact scroll down (with normal 200 px steps).
    {
      std::vector<double> ms;
      for (int pass = 0; pass < passes; ++pass) {
        PageStitcher s;
        (void)s.add(page.crop(0, viewH));
        for (int y = 200; y + viewH <= totalH; y += 200) {
          const Outcome o = timed(s, page.crop(y, viewH), ms);
          check(o == Outcome{Grew{.rows = 200, .at = Edge::End}}, "bench exact grow");
        }
      }
      summarize("exact scroll 200px", ms);
    }

    // Resting (Same).
    {
      PageStitcher s;
      const ScreencopyImage f = page.crop(0, viewH);
      (void)s.add(f);
      std::vector<double> ms;
      for (int i = 0; i < 120; ++i) {
        check(timed(s, f, ms) == Outcome{Same{}}, "bench Same");
      }
      summarize("resting Same", ms);
    }

    // Fixed head/foot + moving scrollbar.
    {
      const auto makeFrame = [&](int top) {
        Canvas c(W, viewH);
        c.rgba = page.crop(top, viewH).rgba;
        drawChrome(c, 64, 48);
        ScreencopyImage f{.width = W, .height = viewH, .yInvert = false, .rgba = std::move(c.rgba)};
        const int thumbY = 64 + (top * (viewH - 64 - 48 - 60)) / (totalH - viewH);
        drawScrollbar(f, 16, 64, thumbY, 60, viewH - 48);
        return f;
      };
      std::vector<double> ms;
      for (int pass = 0; pass < passes; ++pass) {
        PageStitcher s;
        (void)s.add(makeFrame(0));
        for (int y = 200; y + viewH <= totalH; y += 200) {
          const Outcome o = timed(s, makeFrame(y), ms);
          check(o == Outcome{Grew{.rows = 200, .at = Edge::End}}, "bench chrome+scrollbar grow");
        }
      }
      summarize("head+foot+scrollbar 200px", ms);
    }

    // Half-pixel text scroll.
    {
      std::vector<ScreencopyImage> frames;
      for (int i = 0; i <= 30; ++i) {
        frames.push_back(cropHalfPixel(page, i * 200.5, viewH));
      }
      std::vector<double> ms;
      for (int pass = 0; pass < passes + 1; ++pass) {
        PageStitcher s;
        (void)s.add(frames.front());
        for (std::size_t i = 1; i < frames.size(); ++i) {
          check(std::holds_alternative<Grew>(timed(s, frames[i], ms)), "bench half-pixel grow");
        }
      }
      summarize("half-pixel scroll 200.5px", ms);
    }

    // Fast jump (Lost).
    {
      PageStitcher s;
      (void)s.add(page.crop(0, viewH));
      std::vector<double> ms;
      for (int i = 0; i < 120; ++i) {
        const ScreencopyImage f = page.crop(3000 + (i % 10) * 200, viewH);
        check(timed(s, f, ms) == Outcome{Lost{}}, "bench Lost");
      }
      summarize("fast jump Lost", ms);
    }
  }

} // namespace

int main(int argc, char** argv) {
  bool benchOnly = false;
  unsigned runs = 2000;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--bench") {
      benchOnly = true;
    } else if (arg.starts_with("--runs=")) {
      runs = static_cast<unsigned>(std::stoul(std::string(arg.substr(7))));
    }
  }

  if (benchOnly) {
    runBench();
    if (g_failures != 0) {
      std::println(stderr, "{} failures", g_failures);
    }
    return g_failures == 0 ? 0 : 1;
  }

  testFixedHeadAndFoot();
  testFixedSideColumn();
  testScrollbar();
  testBlinkingCursorAndLazyImage();
  testHalfPixelText();
  testTwoColumnsScrollingApart();
  testEqualTableWithCursor();
  testNearCopyAndChangeInPlace();
  testLateBars();
  testPlainStrip();
  testHalfPixelDrift();
  testJoinRate();
  testEndMidStepWindowCloseAndOtherSizes();
  testFastScrollAndRecovery();
  testNoCopyBlocksAndLimits();
  testBgraAndYInvert();
  testRepeatAndBlank();
  testNumberedLines();
  testEqualRows();
  testNarrowNumberColumn();
  testChangedInPlace();
  testChangesOverEqualRows();
  testNumberPages();
  testRandomRuns(runs);

  if (g_failures != 0) {
    std::println(stderr, "{} failures", g_failures);
    return 1;
  }
  std::println("page stitcher: all passed ({} random runs)", runs);
  return 0;
}
