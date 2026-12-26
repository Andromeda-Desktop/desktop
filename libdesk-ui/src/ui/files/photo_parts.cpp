#include "ui/files/photo_parts.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <queue>
#include <thread>
#include <utility>

namespace photo_parts {

  using photo_edit::Picture;
  using photo_edit::Size;

  namespace {
    constexpr float kEpsilon = 1e-4F; // colours closer than a hundredth are one surface
    // The filter leaves an edge a little soft on both sides.
    constexpr float kEdgeLow = 0.12F;
    constexpr float kEdgeHigh = 0.88F;
    // How far apart two kinds of colours are, by how much each varies, for them to begin to decide and to decide alone.
    constexpr float kTold = 3.0F;
    constexpr float kToldWell = 7.0F;
    constexpr float kEven = 5.0F;       // times less varied than the other
    constexpr float kSmooth = 0.0013F; // and no more than this
    constexpr int kTile = 16;
    constexpr float kSpeck = 12.0F; // cells of the model's grid
    constexpr float kDoubt = 3.0F;   // a score below this one says little
    constexpr float kColours = 1.0F; // what the colours count beside a score of nothing
    constexpr float kAlike = 0.02F;  // the square of how far apart two colours of one kind are at most
    constexpr float kUnlike = 0.02F; // of the sure cells: as few as these alike say nothing
    constexpr float kSmall = 48.0F; // and of a thing that it has to be twice as sure of

    std::size_t at(int width, int x, int y) { return (static_cast<std::size_t>(y) * static_cast<std::size_t>(width)) + static_cast<std::size_t>(x); }
    std::uint8_t byte(float v) { return static_cast<std::uint8_t>(std::clamp((v * 255.0F) + 0.5F, 0.0F, 255.0F)); }

    // The mean over a square of `radius` around each pixel, as far as it lies in the picture.
    template <std::size_t N> std::vector<std::array<float, N>> mean(const std::vector<std::array<float, N>>& in, int width, int height, int radius) {
      std::vector<std::array<float, N>> across(in.size());
      const auto count = [radius](int i, int length) { return static_cast<float>(std::min(length - 1, i + radius) - std::max(0, i - radius) + 1); };
      for (int y = 0; y < height; ++y) {
        const auto* row = in.data() + at(width, 0, y);
        auto* out = across.data() + at(width, 0, y);
        std::array<double, N> sum{};
        for (int x = 0; x < std::min(radius, width); ++x) {
          for (std::size_t c = 0; c < N; ++c) {
            sum[c] += row[x][c];
          }
        }
        for (int x = 0; x < width; ++x) {
          const float n = count(x, width);
          for (std::size_t c = 0; c < N; ++c) {
            sum[c] += x + radius < width ? row[x + radius][c] : 0.0F;
            sum[c] -= x - radius - 1 >= 0 ? row[x - radius - 1][c] : 0.0F;
            out[x][c] = static_cast<float>(sum[c]) / n;
          }
        }
      }
      std::vector<std::array<float, N>> all(in.size());
      std::vector<std::array<double, N>> sums(static_cast<std::size_t>(width));
      const auto add = [&](int y, double sign) {
        const auto* row = across.data() + at(width, 0, y);
        for (std::size_t x = 0; x < sums.size(); ++x) {
          for (std::size_t c = 0; c < N; ++c) {
            sums[x][c] += sign * row[x][c];
          }
        }
      };
      for (int y = 0; y < std::min(radius, height); ++y) {
        add(y, 1.0);
      }
      for (int y = 0; y < height; ++y) {
        if (y + radius < height) {
          add(y + radius, 1.0);
        }
        if (y - radius - 1 >= 0) {
          add(y - radius - 1, -1.0);
        }
        const float n = count(y, height);
        auto* out = all.data() + at(width, 0, y);
        for (std::size_t x = 0; x < sums.size(); ++x) {
          for (std::size_t c = 0; c < N; ++c) {
            out[x][c] = static_cast<float>(sums[x][c]) / n;
          }
        }
      }
      return all;
    }

    // Turns over the groups of joined cells of one kind that are small, or that the model is hardly sure of. The largest stays.
    void dropSpecks(std::vector<float>& grid, int width, int height, bool inside, float sure) {
      std::vector<char> seen(grid.size());
      std::vector<std::size_t> group;
      std::vector<std::vector<std::size_t>> doubtful;
      std::size_t largest = 0;
      for (std::size_t from = 0; from < grid.size(); ++from) {
        if (seen[from] != 0 || (grid[from] > 0.0F) != inside) {
          continue;
        }
        group.assign(1, from);
        seen[from] = 1;
        for (std::size_t i = 0; i < group.size(); ++i) {
          const int x = static_cast<int>(group[i] % static_cast<std::size_t>(width));
          const int y = static_cast<int>(group[i] / static_cast<std::size_t>(width));
          for (const auto& [nx, ny] : {std::pair{x - 1, y}, std::pair{x + 1, y}, std::pair{x, y - 1}, std::pair{x, y + 1}}) {
            if (nx < 0 || ny < 0 || nx >= width || ny >= height) {
              continue;
            }
            const std::size_t next = at(width, nx, ny);
            if (seen[next] == 0 && (grid[next] > 0.0F) == inside) {
              seen[next] = 1;
              group.push_back(next);
            }
          }
        }
        largest = std::max(largest, group.size());
        float sum = 0.0F;
        for (const std::size_t cell : group) {
          sum += std::abs(grid[cell]);
        }
        const float cells = static_cast<float>(group.size());
        if (cells < kSpeck || sum < cells * (cells < kSmall ? 2.0F * sure : sure)) {
          doubtful.push_back(group);
        }
      }
      for (const auto& cells : doubtful) {
        for (const std::size_t cell : cells) {
          if (cells.size() < largest) {
            grid[cell] = inside ? -2.0F : 2.0F;
          }
        }
      }
    }

    // Where the model hardly leans either way, the colours do: whether a cell looks more like the cells that it is sure
    // belong to the thing, or like those that it is sure do not.
    void askColours(std::vector<float>& grid, const std::vector<std::array<float, 3>>& colours, int width, int height) {
      std::array<std::vector<std::array<float, 3>>, 2> kinds; // outside, inside
      for (std::size_t i = 0; i < grid.size(); ++i) {
        if (std::abs(grid[i]) > kDoubt) {
          kinds[grid[i] > 0.0F ? 1 : 0].push_back(colours[i]);
        }
      }
      for (auto& kind : kinds) {
        if (kind.size() < 8) {
          return;
        }
        constexpr std::size_t kMost = 256;
        for (std::size_t i = 0; i < std::min(kMost, kind.size()); ++i) {
          kind[i] = kind[i * kind.size() / std::min(kMost, kind.size())];
        }
        kind.resize(std::min(kMost, kind.size()));
      }
      std::vector<std::array<float, 1>> leans(grid.size());
      for (std::size_t i = 0; i < grid.size(); ++i) {
        if (std::abs(grid[i]) > kDoubt) {
          continue;
        }
        const auto density = [&](const std::vector<std::array<float, 3>>& kind) {
          float sum = 0.0F;
          for (const auto& k : kind) {
            const float r = k[0] - colours[i][0];
            const float g = k[1] - colours[i][1];
            const float b = k[2] - colours[i][2];
            sum += std::max(0.0F, 1.0F - (((r * r) + (g * g) + (b * b)) / kAlike));
          }
          return (sum / static_cast<float>(kind.size())) + kUnlike;
        };
        leans[i][0] = std::log(density(kinds[1]) / density(kinds[0]));
      }
      leans = mean(leans, width, height, 1); // what is sure around it does not lean
      for (std::size_t i = 0; i < grid.size(); ++i) {
        // The surer the model is, the less they count.
        grid[i] += leans[i][0] * std::max(0.0F, 1.0F - (std::abs(grid[i]) / kDoubt)) * kColours;
      }
    }

    // Where the model wavers all over a surface, a cell among cells of its own kind is of that kind and not half of it.
    void settle(std::vector<float>& grid, int width, int height) {
      const std::vector<float> said = grid;
      for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
          const bool in = said[at(width, x, y)] > 0.0F;
          bool alone = false;
          for (int ny = std::max(0, y - 1); ny <= std::min(height - 1, y + 1); ++ny) {
            for (int nx = std::max(0, x - 1); nx <= std::min(width - 1, x + 1); ++nx) {
              alone = alone || (said[at(width, nx, ny)] > 0.0F) != in;
            }
          }
          float& cell = grid[at(width, x, y)];
          if (!alone) {
            cell = in ? std::max(cell, 2.0F) : std::min(cell, -2.0F);
          }
        }
      }
    }

    template <typename Op> Mask combined(const Mask& a, const Mask& b, Op op) {
      Mask out = a;
      if (a.cover.size() == b.cover.size()) {
        std::ranges::transform(a.cover, b.cover, out.cover.begin(), op);
      }
      return out;
    }
  } // namespace

  Size maskSize(Size photo) {
    const int side = std::max({photo.width, photo.height, 1});
    if (side <= photo_edit::kMaskPx) {
      return photo;
    }
    const auto part = [&](int v) { return std::max(1, static_cast<int>(static_cast<std::int64_t>(v) * photo_edit::kMaskPx / side)); };
    return {.width = part(photo.width), .height = part(photo.height)};
  }

  Picture guidePicture(const std::uint8_t* rgba, Size photo) {
    const Size size = maskSize(photo);
    return photo_edit::shrunk(rgba, photo, size.width, size.height);
  }

  Guide::Guide(const Picture& photo, int radius) : m_width(photo.width), m_height(photo.height), m_radius(radius) {
    const std::size_t pixels = photo.rgba.size() / 4;
    m_colour.resize(pixels);
    std::vector<std::array<float, 6>> products(pixels);
    for (std::size_t i = 0; i < pixels; ++i) {
      const std::uint8_t* p = photo.rgba.data() + (i * 4);
      const std::array<float, 3> c{static_cast<float>(p[0]) / 255.0F, static_cast<float>(p[1]) / 255.0F, static_cast<float>(p[2]) / 255.0F};
      m_colour[i] = c;
      products[i] = {c[0] * c[0], c[0] * c[1], c[0] * c[2], c[1] * c[1], c[1] * c[2], c[2] * c[2]};
    }
    m_mean = mean(m_colour, m_width, m_height, m_radius);
    m_inverse = mean(products, m_width, m_height, m_radius);
    for (std::size_t i = 0; i < pixels; ++i) {
      const auto& m = m_mean[i];
      auto& v = m_inverse[i];
      const float rr = v[0] - (m[0] * m[0]) + kEpsilon;
      const float rg = v[1] - (m[0] * m[1]);
      const float rb = v[2] - (m[0] * m[2]);
      const float gg = v[3] - (m[1] * m[1]) + kEpsilon;
      const float gb = v[4] - (m[1] * m[2]);
      const float bb = v[5] - (m[2] * m[2]) + kEpsilon;
      const float a = (gg * bb) - (gb * gb);
      const float b = (rb * gb) - (rg * bb);
      const float c = (rg * gb) - (rb * gg);
      const float whole = std::max((rr * a) + (rg * b) + (rb * c), 1e-14F);
      v = {a / whole, b / whole, c / whole, ((rr * bb) - (rb * rb)) / whole, ((rg * rb) - (rr * gb)) / whole, ((rr * gg) - (rg * rg)) / whole};
    }
  }

  std::vector<Guide::Line> Guide::lines(const Mask& mask) const {
    if (mask.width != m_width || mask.height != m_height || mask.cover.size() != m_colour.size()) {
      return std::vector<Line>(m_colour.size());
    }
    std::vector<Line> out(m_colour.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
      const float v = static_cast<float>(mask.cover[i]) / 255.0F;
      out[i] = {m_colour[i][0] * v, m_colour[i][1] * v, m_colour[i][2] * v, v};
    }
    out = mean(out, m_width, m_height, m_radius);
    for (std::size_t i = 0; i < out.size(); ++i) {
      const auto& m = m_mean[i];
      const auto& v = m_inverse[i];
      const float p = out[i][3];
      const float r = out[i][0] - (m[0] * p);
      const float g = out[i][1] - (m[1] * p);
      const float b = out[i][2] - (m[2] * p);
      const std::array<float, 3> slope{(v[0] * r) + (v[1] * g) + (v[2] * b), (v[1] * r) + (v[3] * g) + (v[4] * b), (v[2] * r) + (v[4] * g) + (v[5] * b)};
      out[i] = {slope[0], slope[1], slope[2], p - (slope[0] * m[0]) - (slope[1] * m[1]) - (slope[2] * m[2])};
    }
    return mean(out, m_width, m_height, m_radius);
  }

  Mask Guide::snapped(const Mask& mask) const {
    Mask out{.width = m_width, .height = m_height, .cover = std::vector<std::uint8_t>(m_colour.size())};
    const auto all = lines(mask);
    for (std::size_t i = 0; i < all.size(); ++i) {
      const auto& c = m_colour[i];
      const float v = (all[i][0] * c[0]) + (all[i][1] * c[1]) + (all[i][2] * c[2]) + all[i][3];
      out.cover[i] = byte((v - kEdgeLow) / (kEdgeHigh - kEdgeLow));
    }
    return out;
  }

  Edges::Edges(Picture photo) : picture(std::move(photo)), snap(picture, kSnap), enlarge(picture, kEnlarge) {}

  // A found mask misses what is narrow, such as the sky between two wires, and is a few pixels off everywhere. So where the
  // colours inside it and outside it around a pixel are two kinds, the pixel goes to the kind it is of; elsewhere the mask
  // stands. The narrow filter then draws the edge.
  Mask Edges::found(const Mask& mask) const {
    const Size size{.width = mask.width, .height = mask.height};
    if (size.width != picture.width || size.height != picture.height || mask.cover.empty()) {
      return mask;
    }
    // Both kinds within reach of each pixel, on a third of the size: how many, their colours, and the squares of these.
    constexpr int kLess = 3;
    using Kind = std::array<float, 5>;
    const int width = (size.width + kLess - 1) / kLess;
    const int height = (size.height + kLess - 1) / kLess;
    std::array<std::vector<Kind>, 2> kinds;
    for (auto& kind : kinds) {
      kind.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    }
    const auto colourAt = [this](std::size_t i) {
      const std::uint8_t* p = picture.rgba.data() + (i * 4);
      return std::array<float, 3>{static_cast<float>(p[0]) / 255.0F, static_cast<float>(p[1]) / 255.0F, static_cast<float>(p[2]) / 255.0F};
    };
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const std::size_t from = at(size.width, std::min(size.width - 1, (x * kLess) + 1), std::min(size.height - 1, (y * kLess) + 1));
        const std::uint8_t cover = mask.cover[from];
        if (cover < 40 || cover > 215) {
          const auto c = colourAt(from);
          kinds[cover > 215 ? 1 : 0][at(width, x, y)] = {1.0F, c[0], c[1], c[2], (c[0] * c[0]) + (c[1] * c[1]) + (c[2] * c[2])};
        }
      }
    }
    for (auto& kind : kinds) {
      kind = mean(kind, width, height, kNear / kLess);
      for (Kind& k : kind) {
        if (k[0] > 0.01F) {
          for (std::size_t c = 1; c < k.size(); ++c) {
            k[c] /= k[0];
          }
          k[4] = std::max(0.0F, (k[4] - (k[1] * k[1]) - (k[2] * k[2]) - (k[3] * k[3])) / 3.0F) + 4e-4F; // how much a channel varies
        }
      }
    }
    Mask out = mask;
    for (int y = 0; y < size.height; ++y) {
      for (int x = 0; x < size.width; ++x) {
        const std::size_t near = at(width, x / kLess, y / kLess);
        const Kind& outside = kinds[0][near];
        const Kind& inside = kinds[1][near];
        if (outside[0] <= 0.01F || inside[0] <= 0.01F) {
          continue; // far from any edge
        }
        const std::size_t i = at(size.width, x, y);
        const auto c = colourAt(i);
        const auto apart = [](const auto& a, float r, float g, float b) { return ((a[1] - r) * (a[1] - r)) + ((a[2] - g) * (a[2] - g)) + ((a[3] - b) * (a[3] - b)); };
        const float told = apart(outside, inside[1], inside[2], inside[3]) / (outside[4] + inside[4]);
        // One even surface tells itself from anything else, also where the mask counts some of it to the other side.
        const float least = std::min(outside[4], inside[4]);
        const float even = std::min((std::max(outside[4], inside[4]) / least / kEven) - 1.0F, 2.0F - (least / kSmooth));
        const float by = std::clamp(std::max((told - kTold) / (kToldWell - kTold), even), 0.0F, 1.0F);
        if (by <= 0.0F) {
          continue;
        }
        const float leans = (0.5F * ((apart(outside, c[0], c[1], c[2]) / outside[4]) - (apart(inside, c[0], c[1], c[2]) / inside[4]))) +
            (1.5F * std::log(outside[4] / inside[4]));
        out.cover[i] = byte(std::lerp(static_cast<float>(mask.cover[i]) / 255.0F, std::clamp(0.5F + (leans / 4.0F), 0.0F, 1.0F), by));
      }
    }
    return snap.snapped(out);
  }

  Cover::Cover(const Guide& guide, const Mask& mask)
      : m_lines(guide.lines(mask)), m_width(guide.width()), m_height(guide.height()), m_tilesAcross((guide.width() / kTile) + 1) {
    // A tile also counts for its neighbours: a pixel between two reads both.
    m_any.resize(static_cast<std::size_t>(m_tilesAcross) * static_cast<std::size_t>((m_height / kTile) + 1));
    const int down = (m_height / kTile) + 1;
    for (int y = 0; y < m_height; ++y) {
      for (int x = 0; x < m_width; ++x) {
        const auto& l = m_lines[at(m_width, x, y)];
        if (std::abs(l[0]) + std::abs(l[1]) + std::abs(l[2]) + std::abs(l[3]) < 1e-3F) {
          continue;
        }
        for (const int ty : {std::max(0, y - 1) / kTile, std::min(m_height - 1, y + 1) / kTile}) {
          for (const int tx : {std::max(0, x - 1) / kTile, std::min(m_width - 1, x + 1) / kTile}) {
            if (ty < down) {
              m_any[at(m_tilesAcross, tx, ty)] = 1;
            }
          }
        }
      }
    }
  }

  bool Cover::row(const std::uint8_t* rgba, std::size_t pixels, float u, float v, float du, float dv, float* out) const {
    bool any = false;
    if (m_lines.empty()) {
      return false;
    }
    const auto w = static_cast<float>(m_width);
    const auto h = static_cast<float>(m_height);
    for (std::size_t i = 0; i < pixels; ++i, rgba += 4) {
      const auto n = static_cast<float>(i);
      const float x = std::clamp(((u + (du * n)) * w) - 0.5F, 0.0F, w - 1.0F);
      const float y = std::clamp(((v + (dv * n)) * h) - 0.5F, 0.0F, h - 1.0F);
      const int x0 = static_cast<int>(x);
      const int y0 = static_cast<int>(y);
      if (m_any[at(m_tilesAcross, x0 / kTile, y0 / kTile)] == 0) {
        if (any) {
          out[i] = 0.0F;
        }
        continue;
      }
      if (!any) {
        std::fill(out, out + i, 0.0F);
        any = true;
      }
      const std::size_t right = x0 + 1 < m_width ? 1 : 0;
      const std::size_t below = y0 + 1 < m_height ? static_cast<std::size_t>(m_width) : 0;
      const Guide::Line* l = m_lines.data() + at(m_width, x0, y0);
      const float fx = x - static_cast<float>(x0);
      const float fy = y - static_cast<float>(y0);
      const float w00 = (1.0F - fx) * (1.0F - fy);
      const float w10 = fx * (1.0F - fy);
      const float w01 = (1.0F - fx) * fy;
      const float w11 = fx * fy;
      const auto mixed = [&](std::size_t c) { return (l[0][c] * w00) + (l[right][c] * w10) + (l[below][c] * w01) + (l[below + right][c] * w11); };
      const float cover = (((mixed(0) * static_cast<float>(rgba[0])) + (mixed(1) * static_cast<float>(rgba[1])) + (mixed(2) * static_cast<float>(rgba[2]))) / 255.0F) + mixed(3);
      out[i] = std::clamp(cover, 0.0F, 1.0F);
    }
    return any;
  }

  Way wayBack(int turns, bool mirror) {
    Way way;
    switch (turns & 3) {
    case 1: way = {.u = 0.0F, .v = 1.0F, .uAcross = 0.0F, .vAcross = -1.0F, .uDown = 1.0F, .vDown = 0.0F}; break;
    case 2: way = {.u = 1.0F, .v = 1.0F, .uAcross = -1.0F, .vAcross = 0.0F, .uDown = 0.0F, .vDown = -1.0F}; break;
    case 3: way = {.u = 1.0F, .v = 0.0F, .uAcross = 0.0F, .vAcross = 1.0F, .uDown = -1.0F, .vDown = 0.0F}; break;
    default: break;
    }
    if (mirror) {
      way.u += way.uAcross;
      way.v += way.vAcross;
      way.uAcross = -way.uAcross;
      way.vAcross = -way.vAcross;
    }
    return way;
  }

  Bounds turnedBounds(const Bounds& b, int turns, bool mirror) {
    Bounds out = b;
    for (int i = 0; i < (turns & 3); ++i) {
      out = {.left = 1.0F - out.bottom, .top = out.left, .right = 1.0F - out.top, .bottom = out.right};
    }
    if (mirror) {
      out = {.left = 1.0F - out.right, .top = out.top, .right = 1.0F - out.left, .bottom = out.bottom};
    }
    return out;
  }

  Picture packed(const Picture& shown, const Bounds& region, const Way& back, std::span<const Cover* const> parts) {
    Picture out{.rgba = std::vector<std::uint8_t>(shown.rgba.size()), .width = shown.width, .height = shown.height};
    if (shown.rgba.empty()) {
      return out;
    }
    const float across = (region.right - region.left) / static_cast<float>(shown.width);
    const float down = (region.bottom - region.top) / static_cast<float>(shown.height);
    const auto rows = [&](int from, int to) {
      std::vector<float> cover(static_cast<std::size_t>(shown.width));
      for (int y = from; y < to; ++y) {
        const std::size_t first = at(shown.width, 0, y) * 4;
        const auto begin = back(region.left + (0.5F * across), region.top + ((static_cast<float>(y) + 0.5F) * down));
        for (std::size_t i = 0; i < std::min<std::size_t>(parts.size(), 4); ++i) {
          if (parts[i]->row(shown.rgba.data() + first, cover.size(), begin.x, begin.y, back.uAcross * across, back.vAcross * across, cover.data())) {
            for (std::size_t x = 0; x < cover.size(); ++x) {
              out.rgba[first + (x * 4) + i] = byte(cover[x]);
            }
          }
        }
      }
    };
    const int threads = shown.rgba.size() > 1024 * 1024 ? static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 1U, 8U)) : 1;
    std::vector<std::jthread> workers;
    for (int i = 1; i < threads; ++i) {
      workers.emplace_back(rows, shown.height * i / threads, shown.height * (i + 1) / threads);
    }
    rows(0, shown.height / threads);
    workers.clear(); // joins
    return out;
  }

  Mask turned(const Mask& mask, int turns, bool mirror) {
    const photo_edit::Recipe how{.turns = turns, .mirror = mirror, .grade = {}, .parts = {}, .marks = {}};
    const Size from{.width = mask.width, .height = mask.height};
    const Size size = photo_edit::turnedSize(from, turns);
    Mask out{.width = size.width, .height = size.height, .cover = std::vector<std::uint8_t>(mask.cover.size())};
    for (int y = 0; y < size.height; ++y) {
      const std::size_t first = photo_edit::pixelAt(from, how, 0, y);
      const auto step = size.width > 1 ? static_cast<std::ptrdiff_t>(photo_edit::pixelAt(from, how, 1, y)) - static_cast<std::ptrdiff_t>(first) : 0;
      auto source = static_cast<std::ptrdiff_t>(first);
      for (std::size_t x = at(size.width, 0, y), end = x + static_cast<std::size_t>(size.width); x < end; ++x, source += step) {
        out.cover[x] = mask.cover[static_cast<std::size_t>(source)];
      }
    }
    return out;
  }

  Mask fromScores(std::span<const std::int8_t> scores, int side, const Picture& photo) {
    const Size size{.width = photo.width, .height = photo.height};
    Mask out{.width = size.width, .height = size.height, .cover = {}};
    out.cover.resize(static_cast<std::size_t>(std::max(0, size.width)) * static_cast<std::size_t>(std::max(0, size.height)));
    if (side <= 0 || scores.size() != static_cast<std::size_t>(side) * static_cast<std::size_t>(side) || out.cover.empty()) {
      return out;
    }
    const float across = static_cast<float>(side) / static_cast<float>(size.width); // cells per mask pixel
    const float down = static_cast<float>(side) / static_cast<float>(size.height);
    std::vector<float> grid(scores.size());
    std::vector<std::array<float, 3>> colours(grid.size());
    for (int y = 0; y < side; ++y) {
      for (int x = 0; x < side; ++x) {
        const auto middle = [](int v, float cells, int last) { return std::min(last - 1, static_cast<int>((static_cast<float>(v) + 0.5F) / cells)); };
        const std::uint8_t* p = photo.rgba.data() + (at(size.width, middle(x, across, size.width), middle(y, down, size.height)) * 4);
        colours[at(side, x, y)] = {static_cast<float>(p[0]) / 255.0F, static_cast<float>(p[1]) / 255.0F, static_cast<float>(p[2]) / 255.0F};
        grid[at(side, x, y)] = static_cast<float>(scores[at(side, x, y)]) / 8.0F;
      }
    }
    askColours(grid, colours, side, side);
    dropSpecks(grid, side, side, true, 1.2F);
    dropSpecks(grid, side, side, false, 0.5F);
    settle(grid, side, side);
    for (int y = 0; y < size.height; ++y) {
      const float gy = std::clamp(((static_cast<float>(y) + 0.5F) * down) - 0.5F, 0.0F, static_cast<float>(side - 1));
      const int y0 = static_cast<int>(gy);
      const int y1 = std::min(y0 + 1, side - 1);
      const float fy = gy - static_cast<float>(y0);
      for (int x = 0; x < size.width; ++x) {
        const float gx = std::clamp(((static_cast<float>(x) + 0.5F) * across) - 0.5F, 0.0F, static_cast<float>(side - 1));
        const int x0 = static_cast<int>(gx);
        const int x1 = std::min(x0 + 1, side - 1);
        const float fx = gx - static_cast<float>(x0);
        const float top = std::lerp(grid[at(side, x0, y0)], grid[at(side, x1, y0)], fx);
        const float bottom = std::lerp(grid[at(side, x0, y1)], grid[at(side, x1, y1)], fx);
        out.cover[at(size.width, x, y)] = byte(0.5F + (std::lerp(top, bottom, fy) / 4.0F));
      }
    }
    return out;
  }

  void round(Mask& mask, float x, float y, float radius) {
    const int from = std::max(0, static_cast<int>(y - radius - 1.0F));
    const int to = std::min(mask.height, static_cast<int>(y + radius + 2.0F));
    for (int py = from; py < to; ++py) {
      for (int px = std::max(0, static_cast<int>(x - radius - 1.0F)); px < std::min(mask.width, static_cast<int>(x + radius + 2.0F)); ++px) {
        const float in = radius + 0.5F - std::hypot(static_cast<float>(px) + 0.5F - x, static_cast<float>(py) + 0.5F - y);
        std::uint8_t& cover = mask.cover[at(mask.width, px, py)];
        cover = std::max(cover, byte(std::clamp(in, 0.0F, 1.0F)));
      }
    }
  }

  void dab(Mask& mask, const Picture& guide, float x, float y, float radius) {
    if (mask.width != guide.width || mask.height != guide.height || mask.cover.empty() || radius <= 0.0F) {
      return;
    }
    constexpr int kSame = 5;      // a step between two pixels of one surface
    constexpr int kMost = 110;    // steps that together make an edge
    const int left = std::max(0, static_cast<int>(std::floor(x - radius)));
    const int top = std::max(0, static_cast<int>(std::floor(y - radius)));
    const int right = std::min(mask.width - 1, static_cast<int>(std::ceil(x + radius)));
    const int bottom = std::min(mask.height - 1, static_cast<int>(std::ceil(y + radius)));
    if (left > right || top > bottom) {
      return;
    }
    const int width = right - left + 1;
    const int height = bottom - top + 1;
    std::vector<int> cost(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), kMost + 1);
    using Reached = std::pair<int, std::size_t>;
    std::priority_queue<Reached, std::vector<Reached>, std::greater<>> next;
    const auto reach = [&](int px, int py, int c) {
      const std::size_t i = at(width, px - left, py - top);
      if (c < cost[i]) {
        cost[i] = c;
        next.emplace(c, i);
      }
    };
    // All of the brush's own middle counts as pressed.
    const float middle = std::max(1.0F, radius * 0.3F);
    for (int py = top; py <= bottom; ++py) {
      for (int px = left; px <= right; ++px) {
        if (std::hypot(static_cast<float>(px) + 0.5F - x, static_cast<float>(py) + 0.5F - y) <= middle) {
          reach(px, py, 0);
        }
      }
    }
    while (!next.empty()) {
      const auto [c, i] = next.top();
      next.pop();
      if (c > cost[i]) {
        continue;
      }
      const int px = left + static_cast<int>(i % static_cast<std::size_t>(width));
      const int py = top + static_cast<int>(i / static_cast<std::size_t>(width));
      const std::uint8_t* here = guide.rgba.data() + (at(guide.width, px, py) * 4);
      for (const auto& [nx, ny] : {std::pair{px - 1, py}, std::pair{px + 1, py}, std::pair{px, py - 1}, std::pair{px, py + 1}}) {
        if (nx < left || ny < top || nx > right || ny > bottom || std::hypot(static_cast<float>(nx) + 0.5F - x, static_cast<float>(ny) + 0.5F - y) > radius) {
          continue;
        }
        const std::uint8_t* there = guide.rgba.data() + (at(guide.width, nx, ny) * 4);
        const int step = std::max({std::abs(here[0] - there[0]), std::abs(here[1] - there[1]), std::abs(here[2] - there[2])});
        reach(nx, ny, c + std::max(0, step - kSame));
      }
    }
    for (int py = top; py <= bottom; ++py) {
      for (int px = left; px <= right; ++px) {
        if (cost[at(width, px - left, py - top)] <= kMost) {
          const float rim = std::clamp(radius - std::hypot(static_cast<float>(px) + 0.5F - x, static_cast<float>(py) + 0.5F - y), 0.0F, 1.0F);
          auto& cover = mask.cover[at(mask.width, px, py)];
          cover = std::max(cover, byte(rim));
        }
      }
    }
  }

  Mask together(const Mask& a, const Mask& b) { return combined(a, b, [](std::uint8_t x, std::uint8_t y) { return std::max(x, y); }); }
  Mask without(const Mask& a, const Mask& b) {
    return combined(a, b, [](std::uint8_t x, std::uint8_t y) { return std::min<std::uint8_t>(x, 255 - y); });
  }
  Mask everythingBut(const Mask& a) {
    Mask out = a;
    std::ranges::transform(a.cover, out.cover.begin(), [](std::uint8_t v) { return static_cast<std::uint8_t>(255 - v); });
    return out;
  }
  double share(const Mask& mask) {
    const auto in = std::ranges::count_if(mask.cover, [](std::uint8_t v) { return v > 127; });
    return static_cast<double>(in) / static_cast<double>(std::max<std::size_t>(1, mask.cover.size()));
  }

  bool empty(const Mask& mask) {
    return std::ranges::count_if(mask.cover, [](std::uint8_t v) { return v > 127; }) < 4;
  }

  Bounds boundsOf(const Mask& mask) {
    int left = mask.width;
    int top = mask.height;
    int right = -1;
    int bottom = -1;
    for (int y = 0; y < mask.height; ++y) {
      for (int x = 0; x < mask.width; ++x) {
        if (mask.cover[at(mask.width, x, y)] > 127) {
          left = std::min(left, x);
          right = std::max(right, x);
          top = std::min(top, y);
          bottom = std::max(bottom, y);
        }
      }
    }
    if (right < left) {
      return {};
    }
    const auto w = static_cast<float>(mask.width);
    const auto h = static_cast<float>(mask.height);
    return {.left = static_cast<float>(left) / w, .top = static_cast<float>(top) / h, .right = static_cast<float>(right + 1) / w, .bottom = static_cast<float>(bottom + 1) / h};
  }

} // namespace photo_parts
