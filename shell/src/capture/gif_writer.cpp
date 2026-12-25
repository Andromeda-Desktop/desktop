#include "capture/gif_writer.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>
#include <utility>

namespace {

  constexpr int kColors = 255;
  // The last entry stands for "as it was".
  constexpr std::uint8_t kUnchanged = 255;
  constexpr std::int64_t kShortest = 2; // hundredths; viewers slow down anything shorter
  constexpr std::int64_t kLongest = 65535;

  struct Rgb {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
  };

  std::uint32_t packed(const std::uint8_t* pixel) {
    return static_cast<std::uint32_t>(pixel[0])
        | (static_cast<std::uint32_t>(pixel[1]) << 8U)
        | (static_cast<std::uint32_t>(pixel[2]) << 16U);
  }
  Rgb unpacked(std::uint32_t color) {
    return {
        .r = static_cast<std::uint8_t>(color),
        .g = static_cast<std::uint8_t>(color >> 8U),
        .b = static_cast<std::uint8_t>(color >> 16U),
    };
  }

  // Colors and a number for each. Holds a few thousand at most.
  class ColorTable {
  public:
    static constexpr std::uint32_t kNone = 0xFFFFFFFF;

    ColorTable() : m_slots(kSlots, {kNone, 0}) {}

    // The number of `color`, 0 when it is new; null when the table is full.
    std::uint32_t* find(std::uint32_t color) {
      std::size_t at = (color * 2654435761U) >> (32U - kBits);
      while (m_slots[at].first != color) {
        if (m_slots[at].first == kNone) {
          if (m_size >= kSlots / 2) {
            return nullptr;
          }
          ++m_size;
          m_slots[at] = {color, 0};
          break;
        }
        at = (at + 1) % kSlots;
      }
      return &m_slots[at].second;
    }
    [[nodiscard]] const std::uint32_t* get(std::uint32_t color) const {
      std::size_t at = (color * 2654435761U) >> (32U - kBits);
      while (m_slots[at].first != kNone) {
        if (m_slots[at].first == color) {
          return &m_slots[at].second;
        }
        at = (at + 1) % kSlots;
      }
      return nullptr;
    }
    [[nodiscard]] std::size_t size() const { return m_size; }
    [[nodiscard]] std::vector<std::pair<std::uint32_t, std::uint32_t>> all() const {
      std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
      std::ranges::copy_if(m_slots, std::back_inserter(out), [](const auto& slot) { return slot.first != kNone; });
      return out;
    }

  private:
    static constexpr unsigned kBits = 13;
    static constexpr std::size_t kSlots = std::size_t{1} << kBits;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> m_slots;
    std::size_t m_size = 0;
  };

  // Splits the colors of a picture into boxes with little spread (X. Wu, "Efficient Statistical Computations for
  // Optimal Color Quantization", 1991), five bits a channel.
  class Boxes {
  public:
    Boxes() : m_sums(kSide * kSide * kSide), m_box(kSide * kSide * kSide) {}

    void count(Rgb color) {
      Sums& bin = m_sums[index((color.r >> 3) + 1, (color.g >> 3) + 1, (color.b >> 3) + 1)];
      const auto r = static_cast<std::int64_t>(color.r);
      const auto g = static_cast<std::int64_t>(color.g);
      const auto b = static_cast<std::int64_t>(color.b);
      bin += Sums{.n = 1, .r = r, .g = g, .b = b, .squares = static_cast<double>((r * r) + (g * g) + (b * b))};
    }

    // The colors of at most `most` boxes; boxOf() numbers them in this order.
    std::vector<Rgb> split(std::size_t most) {
      accumulate();
      std::vector<Box> boxes{Box{.low = {0, 0, 0}, .high = {kSide - 1, kSide - 1, kSide - 1}}};
      std::vector<double> spread{0.0};
      if (sum(boxes[0]).n == 0 || most == 0) {
        return {};
      }
      std::size_t next = 0;
      while (boxes.size() < most) {
        Box rest;
        if (cut(boxes[next], rest)) {
          spread[next] = spreadOf(boxes[next]);
          boxes.push_back(rest);
          spread.push_back(spreadOf(rest));
        } else {
          spread[next] = 0.0;
        }
        next = static_cast<std::size_t>(std::ranges::max_element(spread) - spread.begin());
        if (spread[next] <= 0.0) {
          break;
        }
      }
      std::vector<Rgb> colors;
      for (std::size_t i = 0; i < boxes.size(); ++i) {
        const Box& box = boxes[i];
        const Sums all = sum(box);
        const auto mean = [&](std::int64_t channel) {
          return static_cast<std::uint8_t>((channel + (all.n / 2)) / std::max<std::int64_t>(all.n, 1));
        };
        colors.push_back({.r = mean(all.r), .g = mean(all.g), .b = mean(all.b)});
        for (int r = box.low[0] + 1; r <= box.high[0]; ++r) {
          for (int g = box.low[1] + 1; g <= box.high[1]; ++g) {
            for (int b = box.low[2] + 1; b <= box.high[2]; ++b) {
              m_box[index(r, g, b)] = static_cast<std::uint8_t>(i);
            }
          }
        }
      }
      return colors;
    }

    [[nodiscard]] std::uint8_t boxOf(Rgb color) const {
      return m_box[index((color.r >> 3) + 1, (color.g >> 3) + 1, (color.b >> 3) + 1)];
    }

  private:
    static constexpr int kSide = 33;

    struct Sums {
      std::int64_t n = 0;
      std::int64_t r = 0;
      std::int64_t g = 0;
      std::int64_t b = 0;
      double squares = 0.0;
      Sums& operator+=(const Sums& o) {
        n += o.n;
        r += o.r;
        g += o.g;
        b += o.b;
        squares += o.squares;
        return *this;
      }
      Sums operator-(const Sums& o) const {
        return {.n = n - o.n, .r = r - o.r, .g = g - o.g, .b = b - o.b, .squares = squares - o.squares};
      }
      Sums operator+(const Sums& o) const {
        Sums out = *this;
        out += o;
        return out;
      }
    };
    // Bins above `low`, up to and with `high`.
    struct Box {
      std::array<int, 3> low{};
      std::array<int, 3> high{};
    };

    static std::size_t index(int r, int g, int b) { return static_cast<std::size_t>((((r * kSide) + g) * kSide) + b); }

    // Each bin becomes the sum of all bins up to it.
    void accumulate() {
      for (int r = 1; r < kSide; ++r) {
        std::array<Sums, kSide> area{};
        for (int g = 1; g < kSide; ++g) {
          Sums line;
          for (int b = 1; b < kSide; ++b) {
            line += m_sums[index(r, g, b)];
            area[static_cast<std::size_t>(b)] += line;
            m_sums[index(r, g, b)] = m_sums[index(r - 1, g, b)] + area[static_cast<std::size_t>(b)];
          }
        }
      }
    }

    [[nodiscard]] Sums sum(const Box& box) const {
      const auto at = [&](int r, int g, int b) { return m_sums[index(r, g, b)]; };
      const auto& [r0, g0, b0] = box.low;
      const auto& [r1, g1, b1] = box.high;
      return (at(r1, g1, b1) - at(r1, g1, b0) - at(r1, g0, b1) + at(r1, g0, b0))
          - (at(r0, g1, b1) - at(r0, g1, b0) - at(r0, g0, b1) + at(r0, g0, b0));
    }

    static double weight(const Sums& s) {
      if (s.n == 0) {
        return 0.0;
      }
      const auto r = static_cast<double>(s.r);
      const auto g = static_cast<double>(s.g);
      const auto b = static_cast<double>(s.b);
      return ((r * r) + (g * g) + (b * b)) / static_cast<double>(s.n);
    }

    [[nodiscard]] double spreadOf(const Box& box) const {
      const bool oneBin = std::ranges::all_of(std::array{0, 1, 2}, [&](int axis) {
        return box.high[static_cast<std::size_t>(axis)] - box.low[static_cast<std::size_t>(axis)] <= 1;
      });
      if (oneBin) {
        return 0.0;
      }
      const Sums all = sum(box);
      return std::max(all.squares - weight(all), 0.0);
    }

    // Cuts `box` where both parts have the least spread; `rest` is the upper part.
    bool cut(Box& box, Box& rest) const {
      const Sums all = sum(box);
      double best = 0.0;
      std::size_t bestAxis = 0;
      int bestAt = -1;
      for (std::size_t axis = 0; axis < 3; ++axis) {
        for (int at = box.low[axis] + 1; at < box.high[axis]; ++at) {
          Box lower = box;
          lower.high[axis] = at;
          const Sums below = sum(lower);
          const Sums above = all - below;
          if (below.n == 0 || above.n == 0) {
            continue;
          }
          if (const double value = weight(below) + weight(above); value > best) {
            best = value;
            bestAxis = axis;
            bestAt = at;
          }
        }
      }
      if (bestAt < 0) {
        return false;
      }
      rest = box;
      rest.low[bestAxis] = bestAt;
      box.high[bestAxis] = bestAt;
      return true;
    }

    std::vector<Sums> m_sums;
    std::vector<std::uint8_t> m_box;
  };

  // The palette of one stored part, and its pixels as numbers into it.
  struct Indexed {
    std::vector<Rgb> palette;
    std::vector<std::uint8_t> pixels;
  };

  struct Part {
    const std::uint8_t* pixels = nullptr; // RGBA of the first pixel
    const std::uint8_t* before = nullptr; // the same place in the picture on screen; null for the first picture
    std::size_t stride = 0;
    int width = 0;
    int height = 0;

    [[nodiscard]] const std::uint8_t* at(int x, int y) const {
      return pixels + (static_cast<std::size_t>(y) * stride) + (static_cast<std::size_t>(x) * 4U);
    }
    [[nodiscard]] bool unchanged(int x, int y) const {
      if (before == nullptr) {
        return false;
      }
      const std::uint8_t* old = before + (at(x, y) - pixels);
      return packed(old) == packed(at(x, y));
    }
  };

  template <class F> void forEachChanged(const Part& part, F f) {
    for (int y = 0; y < part.height; ++y) {
      for (int x = 0; x < part.width; ++x) {
        if (!part.unchanged(x, y)) {
          f(x, y);
        }
      }
    }
  }

  // Nothing when there are more than kColors different ones.
  std::optional<Indexed> exact(const Part& part) {
    ColorTable table;
    Indexed out{.palette = {}, .pixels = {}};
    out.pixels.assign(static_cast<std::size_t>(part.width) * static_cast<std::size_t>(part.height), kUnchanged);
    for (int y = 0; y < part.height; ++y) {
      for (int x = 0; x < part.width; ++x) {
        if (part.unchanged(x, y)) {
          continue;
        }
        const std::uint32_t color = packed(part.at(x, y));
        std::uint32_t* number = table.find(color);
        if (*number == 0) {
          if (out.palette.size() == static_cast<std::size_t>(kColors)) {
            return std::nullopt;
          }
          out.palette.push_back(unpacked(color));
          *number = static_cast<std::uint32_t>(out.palette.size());
        }
        out.pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(part.width)) + static_cast<std::size_t>(x)] =
            static_cast<std::uint8_t>(*number - 1);
      }
    }
    return out;
  }

  // Large even areas keep their color; everything else shares the colors that are left, dithered in a fixed pattern so
  // that a still part does not flicker.
  Indexed quantized(const Part& part) {
    // An even pixel has the same color as the one to its right or, in the last column, its left.
    const auto even = [&](int x, int y) {
      const int beside = x + 1 < part.width ? x + 1 : x - 1;
      return beside >= 0 && packed(part.at(x, y)) == packed(part.at(beside, y));
    };
    ColorTable areas;
    std::uint32_t changed = 0;
    forEachChanged(part, [&](int x, int y) {
      ++changed;
      if (even(x, y)) {
        if (std::uint32_t* count = areas.find(packed(part.at(x, y))); count != nullptr) {
          ++*count;
        }
      }
    });
    constexpr std::size_t kMostAreas = 96;
    constexpr std::uint32_t kAreaShare = 500;
    auto large = areas.all();
    std::erase_if(large, [&](const auto& area) { return area.second < std::max(changed / kAreaShare, 16U); });
    std::ranges::sort(large, std::greater{}, [](const auto& area) { return std::pair(area.second, area.first); });
    large.resize(std::min(large.size(), kMostAreas));

    Indexed out{.palette = {}, .pixels = {}};
    ColorTable kept;
    for (const auto& [color, count] : large) {
      out.palette.push_back(unpacked(color));
      *kept.find(color) = static_cast<std::uint32_t>(out.palette.size());
    }
    Boxes boxes;
    forEachChanged(part, [&](int x, int y) {
      if (kept.get(packed(part.at(x, y))) == nullptr) {
        boxes.count(unpacked(packed(part.at(x, y))));
      }
    });
    const std::size_t first = out.palette.size();
    const std::vector<Rgb> shared = boxes.split(static_cast<std::size_t>(kColors) - first);
    out.palette.insert(out.palette.end(), shared.begin(), shared.end());

    // Bayer, 4 x 4, about -6 to 6.
    constexpr std::array<std::array<int, 4>, 4> kPattern{
        {{-6, 2, -4, 4}, {5, -2, 6, -1}, {-4, 4, -5, 3}, {6, 0, 5, -2}}
    };
    out.pixels.assign(static_cast<std::size_t>(part.width) * static_cast<std::size_t>(part.height), kUnchanged);
    forEachChanged(part, [&](int x, int y) {
      const std::uint32_t color = packed(part.at(x, y));
      std::uint8_t& pixel =
          out.pixels
              [(static_cast<std::size_t>(y) * static_cast<std::size_t>(part.width)) + static_cast<std::size_t>(x)];
      if (const std::uint32_t* number = kept.get(color); number != nullptr) {
        pixel = static_cast<std::uint8_t>(*number - 1);
        return;
      }
      Rgb rgb = unpacked(color);
      if (!even(x, y)) {
        const int shift = kPattern[static_cast<std::size_t>(y % 4)][static_cast<std::size_t>(x % 4)];
        const auto moved = [&](std::uint8_t channel) {
          return static_cast<std::uint8_t>(std::clamp(channel + shift, 0, 255));
        };
        rgb = {.r = moved(rgb.r), .g = moved(rgb.g), .b = moved(rgb.b)};
      }
      pixel = static_cast<std::uint8_t>(first + boxes.boxOf(rgb));
    });
    return out;
  }

  // GIF's LZW, in blocks of 255 bytes.
  class Packer {
  public:
    Packer(std::vector<std::uint8_t>& out, unsigned bits)
        : m_out(out), m_bits(bits), m_clear(1U << bits), m_table(kSlots, {kNone, 0}) {
      m_out.push_back(static_cast<std::uint8_t>(bits));
      restart();
    }

    void pack(std::span<const std::uint8_t> pixels) {
      std::uint32_t prefix = pixels.front();
      for (const std::uint8_t pixel : pixels.subspan(1)) {
        const std::uint32_t key = (prefix << 8U) | pixel;
        std::size_t at = (key * 2654435761U) >> (32U - kTableBits);
        while (m_table[at].first != kNone && m_table[at].first != key) {
          at = (at + 1) % kSlots;
        }
        if (m_table[at].first == key) {
          prefix = m_table[at].second;
          continue;
        }
        code(prefix);
        if (m_next < kCodes) {
          m_table[at] = {key, m_next};
          // The reader learns a code one step later than this side.
          if (m_next == (1U << m_width) && m_width < 12) {
            ++m_width;
          }
          ++m_next;
        } else {
          restart();
        }
        prefix = pixel;
      }
      code(prefix);
      // The reader has learned one more code by now and may read wider ones.
      if (m_next == (1U << m_width) && m_width < 12) {
        ++m_width;
      }
      code(m_clear + 1);
      if (m_held > 0) {
        byte(static_cast<std::uint8_t>(m_buffer));
      }
      endBlock();
      m_out.push_back(0);
    }

  private:
    static constexpr unsigned kTableBits = 14;
    static constexpr std::size_t kSlots = std::size_t{1} << kTableBits;
    static constexpr std::uint32_t kNone = 0xFFFFFFFF;
    static constexpr std::uint32_t kCodes = 4096;

    void restart() {
      if (m_width != 0) {
        code(m_clear);
      }
      std::ranges::fill(m_table, std::pair{kNone, 0U});
      m_next = m_clear + 2;
      const bool first = m_width == 0;
      m_width = m_bits + 1;
      if (first) {
        code(m_clear);
      }
    }
    void code(std::uint32_t value) {
      m_buffer |= static_cast<std::uint64_t>(value) << m_held;
      m_held += m_width;
      while (m_held >= 8) {
        byte(static_cast<std::uint8_t>(m_buffer));
        m_buffer >>= 8U;
        m_held -= 8;
      }
    }
    void byte(std::uint8_t value) {
      m_block[m_filled++] = value;
      if (m_filled == m_block.size()) {
        endBlock();
      }
    }
    void endBlock() {
      if (m_filled > 0) {
        m_out.push_back(static_cast<std::uint8_t>(m_filled));
        m_out.insert(m_out.end(), m_block.begin(), m_block.begin() + static_cast<std::ptrdiff_t>(m_filled));
        m_filled = 0;
      }
    }

    std::vector<std::uint8_t>& m_out;
    unsigned m_bits;
    std::uint32_t m_clear;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> m_table;
    std::uint32_t m_next = 0;
    unsigned m_width = 0;
    std::uint64_t m_buffer = 0;
    unsigned m_held = 0;
    std::array<std::uint8_t, 255> m_block{};
    std::size_t m_filled = 0;
  };

  std::int64_t hundredths(std::chrono::nanoseconds at) { return (at.count() + 5'000'000) / 10'000'000; }

} // namespace

GifWriter::GifWriter(int width, int height, Sink sink) : m_width(width), m_height(height), m_sink(std::move(sink)) {
  m_ok = width > 0 && height > 0 && width <= kMaxSize && height <= kMaxSize;
}

void GifWriter::put16(int value) {
  put(static_cast<std::uint8_t>(value));
  put(static_cast<std::uint8_t>(value >> 8));
}

void GifWriter::header() {
  constexpr std::array<std::uint8_t, 6> kName{'G', 'I', 'F', '8', '9', 'a'};
  put(kName);
  put16(m_width);
  put16(m_height);
  put(0x70); // eight bits a channel, no shared palette
  put(0);
  put(0);
  // Starts again at the end.
  constexpr std::array<std::uint8_t, 19> kLoop{0x21, 0xFF, 11,  'N', 'E', 'T', 'S', 'C', 'A', 'P',
                                               'E',  '2',  '.', '0', 3,   1,   0,   0,   0};
  put(kLoop);
}

bool GifWriter::flush() {
  m_ok = m_ok && m_sink(m_out);
  m_out.clear();
  return m_ok;
}

std::optional<GifWriter::Box> GifWriter::changedBox(std::span<const std::uint8_t> rgba) const {
  const std::size_t stride = static_cast<std::size_t>(m_width) * 4U;
  int left = m_width;
  int right = -1;
  int top = -1;
  int bottom = -1;
  for (int y = 0; y < m_height; ++y) {
    const std::uint8_t* now = rgba.data() + (static_cast<std::size_t>(y) * stride);
    const std::uint8_t* old = m_shown.data() + (static_cast<std::size_t>(y) * stride);
    if (std::memcmp(now, old, stride) == 0) {
      continue;
    }
    top = top < 0 ? y : top;
    bottom = y;
    const auto differs = [&](int x) { return packed(now + (x * 4)) != packed(old + (x * 4)); };
    int x = 0;
    while (x < left && !differs(x)) {
      ++x;
    }
    left = std::min(left, x);
    x = m_width - 1;
    while (x > right && !differs(x)) {
      --x;
    }
    right = std::max(right, x);
  }
  if (right < left) {
    return std::nullopt;
  }
  return Box{.left = left, .top = top, .width = right - left + 1, .height = bottom - top + 1};
}

bool GifWriter::writePending(std::int64_t until) {
  std::int64_t rest = std::max(until - m_pendingAt, kShortest);
  std::optional<Box> box;
  if (m_hasShown) {
    box = changedBox(m_pending);
  } else {
    box = Box{.left = 0, .top = 0, .width = m_width, .height = m_height};
  }
  bool empty = !box.has_value();
  while (rest > 0) {
    const Box part = empty ? Box{.left = 0, .top = 0, .width = 1, .height = 1} : *box;
    Indexed indexed;
    if (empty) {
      indexed = {.palette = {Rgb{}}, .pixels = {kUnchanged}};
    } else {
      const std::size_t stride = static_cast<std::size_t>(m_width) * 4U;
      const std::size_t offset =
          (static_cast<std::size_t>(part.top) * stride) + (static_cast<std::size_t>(part.left) * 4U);
      const Part pixels{
          .pixels = m_pending.data() + offset,
          .before = m_hasShown ? m_shown.data() + offset : nullptr,
          .stride = stride,
          .width = part.width,
          .height = part.height,
      };
      std::optional<Indexed> same = exact(pixels);
      indexed = same.has_value() ? std::move(*same) : quantized(pixels);
    }

    // The entry for "as it was" comes right after the colors, and the table has 2^bits entries.
    unsigned bits = 2;
    while ((1U << bits) < indexed.palette.size() + 1) {
      ++bits;
    }
    const auto unchanged = static_cast<std::uint8_t>((1U << bits) - 1U);
    std::ranges::replace(indexed.pixels, kUnchanged, unchanged);

    // A time that is left over and too short to show joins this one.
    std::int64_t shown = std::min(rest, kLongest);
    if (rest - shown > 0 && rest - shown < kShortest) {
      shown -= kShortest;
    }
    rest -= shown;

    put(0x21);
    put(0xF9);
    put(4);
    put(0x05); // stays on screen; one entry is see-through
    put16(static_cast<int>(shown));
    put(unchanged);
    put(0);
    put(0x2C);
    put16(part.left);
    put16(part.top);
    put16(part.width);
    put16(part.height);
    put(static_cast<std::uint8_t>(0x80U | (bits - 1)));
    for (std::size_t i = 0; i < (std::size_t{1} << bits); ++i) {
      const Rgb color = i < indexed.palette.size() ? indexed.palette[i] : Rgb{};
      put(color.r);
      put(color.g);
      put(color.b);
    }
    Packer(m_out, bits).pack(indexed.pixels);
    if (!flush()) {
      return false;
    }
    empty = true;
  }
  std::swap(m_shown, m_pending);
  m_hasShown = true;
  m_hasPending = false;
  return true;
}

bool GifWriter::add(std::span<const std::uint8_t> rgba, std::chrono::nanoseconds at) {
  const std::size_t bytes = m_ok ? static_cast<std::size_t>(m_width) * static_cast<std::size_t>(m_height) * 4U : 0;
  if (!m_ok || rgba.size() != bytes) {
    return false;
  }
  std::int64_t now = hundredths(at);
  if (!m_started) {
    m_started = true;
    m_first = now;
    header();
  }
  now = std::max<std::int64_t>(now - m_first, 0);
  if (m_hasPending) {
    if (now - m_pendingAt >= kShortest) {
      if (std::memcmp(m_pending.data(), rgba.data(), bytes) == 0) {
        return true;
      }
      if (!writePending(now)) {
        return false;
      }
    } else {
      now = m_pendingAt;
    }
  }
  m_pending.assign(rgba.begin(), rgba.end());
  m_pendingAt = now;
  m_hasPending = true;
  return true;
}

bool GifWriter::finish(std::chrono::nanoseconds end) {
  if (!m_ok || !m_hasPending) {
    return false;
  }
  if (!writePending(hundredths(end) - m_first)) {
    return false;
  }
  put(0x3B);
  const bool done = flush();
  m_ok = false;
  return done;
}
