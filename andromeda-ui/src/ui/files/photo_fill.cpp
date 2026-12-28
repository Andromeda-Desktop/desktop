#include "ui/files/photo_fill.h"

#include "ui/files/photo_parts.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <random>
#include <thread>
#include <utility>

using photo_edit::Mask;
using photo_edit::Patch;
using photo_edit::PatchPtr;
using photo_edit::Size;

namespace photo_fill {

  namespace {
    constexpr int kReach = 3; // a piece is 7 x 7 pixels
    constexpr int kSide = (2 * kReach) + 1;
    constexpr float kFar = std::numeric_limits<float>::max();
    constexpr std::size_t kMostWorked = 2200000; // pixels around the hole that are worked with; a larger photo is halved first
    constexpr std::size_t kMostHole = 260000;    // the same for the hole itself

    std::size_t cell(int width, int x, int y) { return (static_cast<std::size_t>(y) * static_cast<std::size_t>(width)) + static_cast<std::size_t>(x); }

    struct Spot {
      int x = 0;
      int y = 0;
    };

    // `work(from, to, share)` over n things, a share for each core.
    template <typename Work> void shared(std::size_t n, Work work) {
      const std::size_t shares = std::clamp<std::size_t>(n / 2048, 1, std::clamp(std::thread::hardware_concurrency(), 1U, 8U));
      std::vector<std::jthread> others;
      for (std::size_t i = 1; i < shares; ++i) {
        others.emplace_back(work, n * i / shares, n * (i + 1) / shares, static_cast<unsigned>(i));
      }
      work(0, n / shares, 0U);
    }

    // The photo around the hole at one size, colours 0 to 255.
    struct Scene {
      int width = 0;
      int height = 0;
      std::vector<float> rgb;
      std::vector<std::uint8_t> gone;

      Scene(int w, int h) : width(w), height(h), rgb(cell(w, 0, h) * 3), gone(cell(w, 0, h)) {}
      [[nodiscard]] const float* at(int x, int y) const { return rgb.data() + (cell(width, x, y) * 3); }
    };

    // `scale` pixels each way as one: the mean of those that stay. One that goes takes the whole of it along.
    template <typename Pixel> Scene reduced(int width, int height, int scale, Pixel pixel) {
      Scene out((width + scale - 1) / scale, (height + scale - 1) / scale);
      shared(static_cast<std::size_t>(out.height) * 2048, [&](std::size_t from, std::size_t to, unsigned /*share*/) {
        for (int y = static_cast<int>(from / 2048); y < static_cast<int>(to / 2048); ++y) {
          for (int x = 0; x < out.width; ++x) {
            std::array<float, 3> sum{};
            float n = 0.0F;
            bool gone = false;
            for (int j = y * scale; j < std::min(height, (y + 1) * scale); ++j) {
              for (int i = x * scale; i < std::min(width, (x + 1) * scale); ++i) {
                const auto [colour, stays] = pixel(i, j);
                gone = gone || !stays;
                if (stays) {
                  for (std::size_t c = 0; c < 3; ++c) {
                    sum[c] += static_cast<float>(colour[c]);
                  }
                  n += 1.0F;
                }
              }
            }
            const std::size_t at = cell(out.width, x, y);
            for (std::size_t c = 0; c < 3; ++c) {
              out.rgb[(at * 3) + c] = n > 0.0F ? sum[c] / n : 0.0F;
            }
            out.gone[at] = gone ? 1 : 0;
          }
        }
      });
      return out;
    }

    // A difference that is known where `open` is 0, spread evenly over the rest: what a soap film would do. `push` lifts
    // the film at a pixel.
    void spread(int width, int height, const std::vector<std::uint8_t>& open, const std::vector<float>& push, std::vector<float>& value) {
      const auto settle = [&](int x, int y) {
        std::array<float, 3> sum{};
        float n = 0.0F;
        for (const auto& [dx, dy] : {std::pair{-1, 0}, std::pair{1, 0}, std::pair{0, -1}, std::pair{0, 1}}) {
          if (x + dx < 0 || y + dy < 0 || x + dx >= width || y + dy >= height) {
            continue;
          }
          const float* v = value.data() + (cell(width, x + dx, y + dy) * 3);
          for (std::size_t c = 0; c < 3; ++c) {
            sum[c] += v[c];
          }
          n += 1.0F;
        }
        for (std::size_t c = 0; c < 3 && n > 0.0F; ++c) {
          value[(cell(width, x, y) * 3) + c] = (sum[c] + push[(cell(width, x, y) * 3) + c]) / n;
        }
      };
      if (std::min(width, height) > 3 && std::max(width, height) > 8) {
        const int w = (width + 1) / 2;
        const int h = (height + 1) / 2;
        std::vector<std::uint8_t> less(cell(w, 0, h));
        std::vector<float> half(less.size() * 3);
        std::vector<float> pushed(half.size());
        for (int y = 0; y < h; ++y) {
          for (int x = 0; x < w; ++x) {
            const std::size_t to = cell(w, x, y);
            float n = 0.0F;
            for (const auto& [i, j] : {std::pair{0, 0}, std::pair{1, 0}, std::pair{0, 1}, std::pair{1, 1}}) {
              const int sx = (x * 2) + i;
              const int sy = (y * 2) + j;
              if (sx >= width || sy >= height) {
                continue;
              }
              for (std::size_t c = 0; c < 3; ++c) {
                pushed[(to * 3) + c] += push[(cell(width, sx, sy) * 3) + c];
              }
              if (open[cell(width, sx, sy)] == 0) {
                for (std::size_t c = 0; c < 3; ++c) {
                  half[(to * 3) + c] += value[(cell(width, sx, sy) * 3) + c];
                }
                n += 1.0F;
              }
            }
            less[to] = n == 0.0F ? 1 : 0;
            for (std::size_t c = 0; c < 3 && n > 0.0F; ++c) {
              half[(to * 3) + c] /= n;
            }
          }
        }
        spread(w, h, less, pushed, half);
        for (int y = 0; y < height; ++y) {
          for (int x = 0; x < width; ++x) {
            if (open[cell(width, x, y)] != 0) {
              std::copy_n(half.data() + (cell(w, x / 2, y / 2) * 3), 3, value.data() + (cell(width, x, y) * 3));
            }
          }
        }
      }
      const int rounds = std::max(width, height) > 8 ? 12 : 60;
      for (int round = 0; round < rounds * 2; ++round) {
        for (int y = 0; y < height; ++y) {
          for (int x = (y + round) & 1; x < width; x += 2) {
            if (open[cell(width, x, y)] != 0) {
              settle(x, y);
            }
          }
        }
      }
    }

    // Finds for every piece that touches the hole the piece of the photo most like it, and paints the hole from them.
    class Filler {
    public:
      // Pieces come from no further away than `around` times the hole's size.
      Filler(Scene& scene, float around)
          : m_scene(scene), m_from(scene.gone.size()), m_cost(scene.gone.size(), kFar), m_whole(scene.gone.size()) {
        // How many go within reach of a pixel, by running sums.
        const int w = scene.width;
        std::vector<int> sums(cell(w + 1, 0, scene.height + 1));
        for (int y = 0; y < scene.height; ++y) {
          for (int x = 0; x < w; ++x) {
            sums[cell(w + 1, x + 1, y + 1)] = sums[cell(w + 1, x, y + 1)] + sums[cell(w + 1, x + 1, y)] - sums[cell(w + 1, x, y)] + scene.gone[cell(w, x, y)];
          }
        }
        int left = w;
        int top = scene.height;
        int right = 0;
        int bottom = 0;
        for (int y = 0; y < scene.height; ++y) {
          for (int x = 0; x < w; ++x) {
            if (scene.gone[cell(w, x, y)] != 0) {
              left = std::min(left, x);
              top = std::min(top, y);
              right = std::max(right, x);
              bottom = std::max(bottom, y);
            }
          }
        }
        const int near = std::max(static_cast<int>(static_cast<float>(std::max(right - left, bottom - top)) * around), 16);
        for (int y = kReach; y < scene.height - kReach; ++y) {
          for (int x = kReach; x < w - kReach; ++x) {
            const bool reached = x >= left - near && x <= right + near && y >= top - near && y <= bottom + near;
            const int gone = sums[cell(w + 1, x + kReach + 1, y + kReach + 1)] - sums[cell(w + 1, x - kReach, y + kReach + 1)] -
                sums[cell(w + 1, x + kReach + 1, y - kReach)] + sums[cell(w + 1, x - kReach, y - kReach)];
            m_whole[cell(w, x, y)] = gone == 0 && reached ? 1 : 0;
            if (gone != 0) {
              m_wanted.push_back(static_cast<int>(cell(w, x, y)));
            } else if (reached) {
              m_sources.push_back(static_cast<int>(cell(w, x, y)));
            }
          }
        }
      }
      [[nodiscard]] bool possible() const { return m_sources.size() >= 16 && !m_wanted.empty(); }
      [[nodiscard]] const Scene& scene() const { return m_scene; }
      [[nodiscard]] bool isSource(int x, int y) const {
        return x >= kReach && y >= kReach && x < m_scene.width - kReach && y < m_scene.height - kReach && m_whole[cell(m_scene.width, x, y)] != 0;
      }
      // Where the piece at x, y comes from.
      [[nodiscard]] Spot source(int x, int y) const {
        const std::size_t at = cell(m_scene.width, x, y);
        return m_whole[at] != 0 ? Spot{.x = x, .y = y} : m_from[at];
      }
      // How badly the pieces fit, all together.
      [[nodiscard]] float unrest() const {
        double sum = 0.0;
        for (const int i : m_wanted) {
          sum += std::min(m_cost[static_cast<std::size_t>(i)], 1e7F);
        }
        return static_cast<float>(sum / static_cast<double>(std::max<std::size_t>(1, m_wanted.size())));
      }

      // Each piece's source from the same search at half this size.
      void startFrom(const Filler& half) {
        for (const int i : m_wanted) {
          const int x = i % m_scene.width;
          const int y = i / m_scene.width;
          const Spot s = half.source(std::min(x / 2, half.m_scene.width - 1), std::min(y / 2, half.m_scene.height - 1));
          m_from[static_cast<std::size_t>(i)] = {.x = (s.x * 2) + (x & 1), .y = (s.y * 2) + (y & 1)};
          m_cost[static_cast<std::size_t>(i)] = 1.0F;
        }
      }
      void startAnywhere(unsigned seed) {
        std::minstd_rand random(seed + 1);
        for (const int i : m_wanted) {
          const int s = m_sources[random() % m_sources.size()];
          m_from[static_cast<std::size_t>(i)] = {.x = s % m_scene.width, .y = s / m_scene.width};
          m_cost[static_cast<std::size_t>(i)] = 1.0F;
        }
      }

      void search(int rounds, unsigned seed, int widest) {
        shared(m_wanted.size(), [&](std::size_t from, std::size_t to, unsigned /*share*/) {
          for (std::size_t k = from; k < to; ++k) {
            const int i = m_wanted[k];
            const auto at = static_cast<std::size_t>(i);
            const Spot s = m_from[at];
            m_cost[at] = isSource(s.x, s.y) ? unlike(i, s, kFar) : kFar;
          }
        });
        for (int round = 0; round < rounds; ++round) {
          const std::vector<Spot> before = m_from; // what another share works on is read as it was
          shared(m_wanted.size(), [&](std::size_t from, std::size_t to, unsigned share) {
            std::minstd_rand random(seed + (static_cast<unsigned>(round) * 97U) + (share * 13U) + 1U);
            const int back = (round & 1) != 0 ? 1 : -1; // the neighbour that this round has been to before
            for (std::size_t k = 0; k < to - from; ++k) {
              const int i = m_wanted[(round & 1) != 0 ? to - 1 - k : from + k];
              const int x = i % m_scene.width;
              const int y = i / m_scene.width;
              // What goes on from the neighbours' pieces.
              for (const auto& [dx, dy] : {std::pair{back, 0}, std::pair{0, back}}) {
                if (x + dx >= kReach && y + dy >= kReach && x + dx < m_scene.width - kReach && y + dy < m_scene.height - kReach) {
                  const int beside = static_cast<int>(cell(m_scene.width, x + dx, y + dy));
                  const bool own = beside >= m_wanted[from] && beside <= m_wanted[to - 1];
                  const Spot s = own || m_whole[static_cast<std::size_t>(beside)] != 0 ? source(x + dx, y + dy) : before[static_cast<std::size_t>(beside)];
                  consider(i, {.x = s.x - dx, .y = s.y - dy});
                }
              }
              // And others, near and far.
              const auto off = [&random](int reach) { return static_cast<int>(random() % static_cast<unsigned>((2 * reach) + 1)) - reach; };
              for (int reach = widest; reach >= 1; reach /= 2) {
                const Spot s = m_cost[static_cast<std::size_t>(i)] < kFar ? m_from[static_cast<std::size_t>(i)] : Spot{.x = x, .y = y};
                consider(i, {.x = s.x + off(reach), .y = s.y + off(reach)});
              }
              for (int more = 0; more < 8 && m_cost[static_cast<std::size_t>(i)] == kFar; ++more) {
                const int s = m_sources[random() % m_sources.size()];
                consider(i, {.x = s % m_scene.width, .y = s / m_scene.width});
              }
            }
          });
        }
      }

      // Paints `these` pixels from all the pieces that lie over them, the fitting ones first. `wide` is how far a piece
      // counts beside its middle: less of it is sharper. Returns how much changed.
      float paint(const std::vector<int>& these, float wide = 9.0F) {
        std::vector<float> costs;
        costs.reserve(m_wanted.size());
        for (const int i : m_wanted) {
          costs.push_back(m_cost[static_cast<std::size_t>(i)]);
        }
        const auto most = costs.begin() + static_cast<std::ptrdiff_t>(costs.size() * 3 / 4);
        std::ranges::nth_element(costs, most);
        const float usual = std::max(*most, 1e-3F);
        std::vector<float> fresh(these.size() * 3);
        shared(these.size(), [&](std::size_t from, std::size_t to, unsigned /*share*/) {
          for (std::size_t k = from; k < to; ++k) {
            const int x = these[k] % m_scene.width;
            const int y = these[k] / m_scene.width;
            std::array<float, 3> sum{};
            float all = 0.0F;
            for (int j = -kReach; j <= kReach; ++j) {
              for (int i = -kReach; i <= kReach; ++i) {
                const int px = x + i;
                const int py = y + j;
                if (px < kReach || py < kReach || px >= m_scene.width - kReach || py >= m_scene.height - kReach) {
                  continue;
                }
                const std::size_t piece = cell(m_scene.width, px, py);
                const Spot s = m_from[piece];
                if (m_whole[piece] != 0 || !isSource(s.x, s.y)) {
                  continue;
                }
                const float weight = (std::exp(-m_cost[piece] / (2.0F * usual)) * std::exp(-static_cast<float>((i * i) + (j * j)) / wide)) + 1e-6F;
                const float* colour = m_scene.at(s.x - i, s.y - j);
                for (std::size_t c = 0; c < 3; ++c) {
                  sum[c] += weight * colour[c];
                }
                all += weight;
              }
            }
            const float* now = m_scene.at(x, y);
            for (std::size_t c = 0; c < 3; ++c) {
              fresh[(k * 3) + c] = all > 0.0F ? sum[c] / all : now[c];
            }
          }
        });
        float changed = 0.0F;
        for (std::size_t k = 0; k < these.size(); ++k) {
          for (std::size_t c = 0; c < 3; ++c) {
            float& colour = m_scene.rgb[(static_cast<std::size_t>(these[k]) * 3) + c];
            changed += std::abs(fresh[(k * 3) + c] - colour);
            colour = fresh[(k * 3) + c];
          }
        }
        return changed / static_cast<float>(std::max<std::size_t>(1, these.size()));
      }

    private:
      // How unlike two pieces are; what is known of the photo counts more than what was only filled in.
      [[nodiscard]] float unlike(int piece, Spot s, float enough) const {
        const int x = piece % m_scene.width;
        const int y = piece / m_scene.width;
        float sum = 0.0F;
        for (int j = -kReach; j <= kReach && sum <= enough; ++j) {
          const float* a = m_scene.at(x - kReach, y + j);
          const float* b = m_scene.at(s.x - kReach, s.y + j);
          const std::uint8_t* gone = m_scene.gone.data() + cell(m_scene.width, x - kReach, y + j);
          for (int i = 0; i < kSide; ++i, a += 3, b += 3) {
            const float r = a[0] - b[0];
            const float g = a[1] - b[1];
            const float l = a[2] - b[2];
            sum += (gone[i] != 0 ? 1.0F : 3.0F) * ((r * r) + (g * g) + (l * l));
          }
        }
        return sum;
      }
      void consider(int piece, Spot s) {
        const auto at = static_cast<std::size_t>(piece);
        if (isSource(s.x, s.y)) {
          if (const float cost = unlike(piece, s, m_cost[at]); cost < m_cost[at]) {
            m_cost[at] = cost;
            m_from[at] = s;
          }
        }
      }

      Scene& m_scene;
      std::vector<Spot> m_from;
      std::vector<float> m_cost;
      std::vector<std::uint8_t> m_whole; // a piece without anything that goes
      std::vector<int> m_sources;
      std::vector<int> m_wanted; // the pieces that touch the hole
    };

    // The hole in the colours of its rim, to begin with.
    void flood(Scene& scene, const std::vector<int>& hole) {
      std::vector<std::uint8_t> open = scene.gone;
      std::vector<int> left = hole;
      while (!left.empty()) {
        std::vector<int> next;
        std::vector<std::pair<int, std::array<float, 3>>> found;
        for (const int i : left) {
          const int x = i % scene.width;
          const int y = i / scene.width;
          std::array<float, 3> sum{};
          float n = 0.0F;
          for (int ny = std::max(0, y - 1); ny <= std::min(scene.height - 1, y + 1); ++ny) {
            for (int nx = std::max(0, x - 1); nx <= std::min(scene.width - 1, x + 1); ++nx) {
              if (open[cell(scene.width, nx, ny)] == 0) {
                const float* colour = scene.at(nx, ny);
                for (std::size_t c = 0; c < 3; ++c) {
                  sum[c] += colour[c];
                }
                n += 1.0F;
              }
            }
          }
          if (n > 0.0F) {
            found.emplace_back(i, std::array{sum[0] / n, sum[1] / n, sum[2] / n});
          } else {
            next.push_back(i);
          }
        }
        if (found.empty()) {
          return;
        }
        for (const auto& [i, colour] : found) {
          open[static_cast<std::size_t>(i)] = 0;
          std::ranges::copy(colour, scene.rgb.begin() + (static_cast<std::ptrdiff_t>(i) * 3));
        }
        left = std::move(next);
      }
    }

    std::vector<int> allGone(const Scene& scene) {
      std::vector<int> out;
      for (std::size_t i = 0; i < scene.gone.size(); ++i) {
        if (scene.gone[i] != 0) {
          out.push_back(static_cast<int>(i));
        }
      }
      return out;
    }

    struct Box {
      int left = 0;
      int top = 0;
      int right = 0;
      int bottom = 0;
    };

    // Takes away the seams. What the pieces would paint just outside the hole is not quite what is there, and where two
    // pieces meet their light may differ a little: both differences are spread over the hole. `painted(x, y, colour)` is
    // what the pieces paint there, `real(x, y)` what the photo has beside the hole, and `step(x, y, nx, ny)` how much the
    // colour changes between two neighbours in the pieces themselves.
    template <typename Painted, typename Real, typename StepTo, typename Put>
    void close(Box box, int width, int height, const std::vector<std::uint8_t>& gone, Painted painted, Real real, StepTo step, Put put) {
      box = {.left = std::max(0, box.left - 1), .top = std::max(0, box.top - 1), .right = std::min(width, box.right + 1), .bottom = std::min(height, box.bottom + 1)};
      const int w = box.right - box.left;
      const int h = box.bottom - box.top;
      const std::size_t n = cell(w, 0, h);
      enum : std::uint8_t { Out, Rim, In };
      std::vector<std::uint8_t> kind(n);
      std::vector<std::uint8_t> open(n, 1);
      std::vector<float> now(n * 3);
      std::vector<float> value(n * 3);
      std::vector<float> push(n * 3);
      const auto rows = [&](auto work) {
        shared(static_cast<std::size_t>(h) * 2048, [&](std::size_t from, std::size_t to, unsigned /*share*/) {
          for (int y = static_cast<int>(from / 2048); y < static_cast<int>(to / 2048); ++y) {
            for (int x = 0; x < w; ++x) {
              work(x, y, cell(w, x, y));
            }
          }
        });
      };
      rows([&](int x, int y, std::size_t at) {
        const int px = x + box.left;
        const int py = y + box.top;
        bool in = gone[cell(width, px, py)] != 0;
        kind[at] = in ? In : Out;
        for (int ny = std::max(0, py - 1); !in && ny <= std::min(height - 1, py + 1); ++ny) {
          for (int nx = std::max(0, px - 1); nx <= std::min(width - 1, px + 1); ++nx) {
            in = in || gone[cell(width, nx, ny)] != 0;
          }
        }
        std::array<float, 3> colour{};
        if (!in || !painted(px, py, colour)) {
          return;
        }
        std::ranges::copy(colour, now.begin() + static_cast<std::ptrdiff_t>(at * 3));
        if (kind[at] == Out) {
          kind[at] = Rim;
          open[at] = 0;
          const std::array<float, 3> is = real(px, py);
          for (std::size_t c = 0; c < 3; ++c) {
            value[(at * 3) + c] = is[c] - colour[c];
          }
        }
      });
      // Where the photo differs far more than along most of the rim, something else begins there: that is no light to spread, or
      // it would lie as a shade on the sky beside it.
      std::vector<float> apart;
      const auto most3 = [&value](std::size_t at) { return std::max({std::abs(value[at * 3]), std::abs(value[(at * 3) + 1]), std::abs(value[(at * 3) + 2])}); };
      for (std::size_t at = 0; at < n; ++at) {
        if (kind[at] == Rim) {
          apart.push_back(most3(at));
        }
      }
      if (!apart.empty()) {
        constexpr float kLight = 40.0F;
        constexpr float kTimes = 4.0F;
        const auto middle = apart.begin() + static_cast<std::ptrdiff_t>(apart.size() / 2);
        std::ranges::nth_element(apart, middle);
        const float limit = std::max(kLight, kTimes * *middle);
        for (std::size_t at = 0; at < n; ++at) {
          if (kind[at] == Rim && most3(at) > limit) {
            open[at] = 1;
            std::fill_n(value.begin() + static_cast<std::ptrdiff_t>(at * 3), 3, 0.0F);
          }
        }
      }
      rows([&](int x, int y, std::size_t at) {
        if (kind[at] != In) {
          return;
        }
        for (const auto& [dx, dy] : {std::pair{-1, 0}, std::pair{1, 0}, std::pair{0, -1}, std::pair{0, 1}}) {
          if (x + dx < 0 || y + dy < 0 || x + dx >= w || y + dy >= h || kind[cell(w, x + dx, y + dy)] == Out) {
            continue;
          }
          const std::size_t beside = cell(w, x + dx, y + dy) * 3;
          std::array<float, 3> by = step(x + box.left, y + box.top, x + dx + box.left, y + dy + box.top);
          float most = 0.0F;
          for (std::size_t c = 0; c < 3; ++c) {
            by[c] -= now[(at * 3) + c] - now[beside + c];
            most = std::max(most, std::abs(by[c]));
          }
          // A larger one is no seam but an edge, and stays.
          constexpr float kSeam = 24.0F;
          const float part = std::max(0.0F, 1.0F - ((most / kSeam) * (most / kSeam)));
          for (std::size_t c = 0; c < 3; ++c) {
            push[(at * 3) + c] += by[c] * part;
          }
        }
      });
      spread(w, h, open, push, value);
      rows([&](int x, int y, std::size_t at) {
        if (kind[at] == In) {
          std::array<float, 3> colour{};
          for (std::size_t c = 0; c < 3; ++c) {
            colour[c] = std::clamp(now[(at * 3) + c] + value[(at * 3) + c], 0.0F, 255.0F);
          }
          put(x + box.left, y + box.top, colour);
        }
      });
    }

    template <typename Each> void neighbours(const Scene& scene, Spot s, Each each) {
      for (int y = std::max(0, s.y - 1); y <= std::min(scene.height - 1, s.y + 1); ++y) {
        for (int x = std::max(0, s.x - 1); x <= std::min(scene.width - 1, s.x + 1); ++x) {
          each(Spot{.x = x, .y = y});
        }
      }
    }
    template <typename Each> void everywhere(const Scene& scene, Each each) {
      for (int y = 0; y < scene.height; ++y) {
        for (int x = 0; x < scene.width; ++x) {
          each(Spot{.x = x, .y = y}, cell(scene.width, x, y));
        }
      }
    }

    // Steps from where `gone` is `from`, up to `reach` of them; beyond it, one more.
    std::vector<int> stepsFrom(const Scene& scene, std::uint8_t from, int reach) {
      std::vector<int> steps(scene.gone.size(), reach + 1);
      std::vector<Spot> edge;
      everywhere(scene, [&](Spot s, std::size_t at) {
        if (scene.gone[at] == from) {
          steps[at] = 0;
          edge.push_back(s);
        }
      });
      for (std::size_t i = 0; i < edge.size(); ++i) {
        const int next = steps[cell(scene.width, edge[i].x, edge[i].y)] + 1;
        if (next > reach) {
          break;
        }
        neighbours(scene, edge[i], [&](Spot s) {
          if (int& now = steps[cell(scene.width, s.x, s.y)]; now > next) {
            now = next;
            edge.push_back(s);
          }
        });
      }
      return steps;
    }

    // The ground around each pixel: its mean colour, found without the hole and without what stands out from it.
    struct Ground {
      std::vector<std::uint8_t> known;
      std::vector<float> off;    // how far the pixel is from its ground
      std::vector<float> strays; // how far the ground is from itself
    };
    // The sum of `value(i)` over the square of `around` pixels about each one.
    template <typename Value> auto summed(const Scene& scene, int around, Value value) {
      const int w = scene.width;
      const int h = scene.height;
      std::vector<std::array<double, 4>> sums(cell(w + 1, 0, h + 1));
      for (int y = 0; y < h; ++y) {
        std::array<double, 4> row{};
        for (int x = 0; x < w; ++x) {
          const std::array<float, 4> v = value(cell(w, x, y));
          for (std::size_t c = 0; c < 4; ++c) {
            row[c] += static_cast<double>(v[c]);
            sums[cell(w + 1, x + 1, y + 1)][c] = sums[cell(w + 1, x + 1, y)][c] + row[c];
          }
        }
      }
      return [sums = std::move(sums), w, h, around](Spot s) {
        const int x0 = std::max(0, s.x - around);
        const int y0 = std::max(0, s.y - around);
        const int x1 = std::min(w, s.x + around + 1);
        const int y1 = std::min(h, s.y + around + 1);
        std::array<double, 4> out{};
        for (std::size_t c = 0; c < 4; ++c) {
          out[c] = sums[cell(w + 1, x1, y1)][c] - sums[cell(w + 1, x0, y1)][c] - sums[cell(w + 1, x1, y0)][c] + sums[cell(w + 1, x0, y0)][c];
        }
        return out;
      };
    }
    Ground groundOf(const Scene& scene, int around) {
      const std::size_t n = scene.gone.size();
      const double least = 0.05 * static_cast<double>(((2 * around) + 1) * ((2 * around) + 1));
      Ground out{.known = std::vector<std::uint8_t>(n), .off = std::vector<float>(n), .strays = std::vector<float>(n)};
      std::vector<float> weight(n);
      std::ranges::transform(scene.gone, weight.begin(), [](std::uint8_t gone) { return gone != 0 ? 0.0F : 1.0F; });
      for (int round = 0; round < 3; ++round) {
        const auto colours = summed(scene, around, [&](std::size_t i) {
          const float* p = scene.rgb.data() + (i * 3);
          return std::array{p[0] * weight[i], p[1] * weight[i], p[2] * weight[i], weight[i]};
        });
        everywhere(scene, [&](Spot s, std::size_t i) {
          const auto sum = colours(s);
          out.known[i] = sum[3] > least ? 1 : 0;
          out.off[i] = 0.0F;
          for (std::size_t c = 0; c < 3 && out.known[i] != 0; ++c) {
            out.off[i] = std::max(out.off[i], std::abs(scene.rgb[(i * 3) + c] - static_cast<float>(sum[c] / sum[3])));
          }
        });
        const auto offs = summed(scene, around, [&](std::size_t i) { return std::array{out.off[i] * weight[i], weight[i], 0.0F, 0.0F}; });
        everywhere(scene, [&](Spot s, std::size_t i) {
          const auto sum = offs(s);
          out.strays[i] = sum[1] > 0.0 ? static_cast<float>(sum[0] / sum[1]) : 0.0F;
        });
        for (std::size_t i = 0; i < n; ++i) {
          weight[i] = scene.gone[i] == 0 && out.off[i] <= std::max(4.0F, 2.5F * out.strays[i]) ? 1.0F : 0.0F;
        }
      }
      return out;
    }

    enum Kind : std::uint8_t { Plain, Odd, Else }; // Else: stands out where the ground is not plain, so it may be anything
    constexpr std::size_t kLeastThing = 4;         // pixels; fewer are grain

    // Things before a plain ground that touch the hole and end near it, a gap of a pixel or two included.
    void addHanging(const Scene& scene, const std::vector<int>& steps, const std::vector<std::uint8_t>& kind, int reach, std::vector<Spot>& more) {
      const auto at = [&](Spot s) { return cell(scene.width, s.x, s.y); };
      std::vector<std::uint8_t> open(kind.size());
      everywhere(scene, [&](Spot s, std::size_t i) {
        if (kind[i] == Odd) {
          neighbours(scene, s, [&](Spot b) { open[at(b)] = scene.gone[at(b)] == 0 ? 1 : 0; });
        }
      });
      everywhere(scene, [&](Spot first, std::size_t i) {
        if (std::exchange(open[i], std::uint8_t{0}) == 0) {
          return;
        }
        std::vector<Spot> thing{first};
        std::size_t odd = 0;
        bool hangs = false;
        bool ends = true;
        for (std::size_t k = 0; k < thing.size(); ++k) {
          const std::size_t here = at(thing[k]);
          odd += kind[here] == Odd ? 1 : 0;
          hangs = hangs || steps[here] <= 2;
          ends = ends && steps[here] < reach;
          neighbours(scene, thing[k], [&](Spot s) {
            ends = ends && kind[at(s)] != Else;
            if (std::exchange(open[at(s)], std::uint8_t{0}) != 0) {
              thing.push_back(s);
            }
          });
        }
        if (hangs && ends && odd >= kLeastThing) {
          more.insert(more.end(), thing.begin(), thing.end());
        }
      });
    }

    // Whether what goes is out of focus: no step near its outline is large beside the difference between it and the rest.
    bool blurred(const Scene& whole, const std::vector<int>& steps) {
      constexpr int kNear = 8;
      constexpr float kSharp = 0.2F;
      const std::vector<int> inside = stepsFrom(whole, 0, kNear);
      std::vector<float> edges;
      std::array<std::vector<float>, 3> colours;
      everywhere(whole, [&](Spot s, std::size_t i) {
        if (steps[i] > kNear || inside[i] > kNear || s.x == 0 || s.y == 0) {
          return;
        }
        float edge = 0.0F;
        for (std::size_t c = 0; c < 3; ++c) {
          const float v = whole.at(s.x, s.y)[c];
          edge = std::max({edge, std::abs(v - whole.at(s.x - 1, s.y)[c]), std::abs(v - whole.at(s.x, s.y - 1)[c])});
          colours[c].push_back(v);
        }
        edges.push_back(edge);
      });
      if (edges.empty()) {
        return false;
      }
      const auto share = [](std::vector<float>& values, std::size_t percent) {
        const auto it = values.begin() + static_cast<std::ptrdiff_t>((values.size() - 1) * percent / 100);
        std::ranges::nth_element(values, it);
        return *it;
      };
      float apart = 0.0F;
      for (auto& values : colours) {
        apart = std::max(apart, share(values, 95) - share(values, 5));
      }
      return share(edges, 95) < kSharp * apart;
    }

    // The rim of a blurred thing, which fades into its ground: from the ground towards the hole, always further from the ground,
    // with no step on the way.
    void addFading(const Scene& scene, const std::vector<int>& steps, const std::vector<std::uint8_t>& kind, const Ground& ground, int reach, std::vector<Spot>& more) {
      constexpr float kSoft = 7.0F;
      const auto at = [&](Spot s) { return cell(scene.width, s.x, s.y); };
      std::vector<std::uint8_t> fades(kind.size());
      std::vector<Spot> way;
      everywhere(scene, [&](Spot s, std::size_t i) {
        if (scene.gone[i] == 0 && steps[i] <= reach && kind[i] == Plain) {
          way.push_back(s);
        }
      });
      for (std::size_t k = 0; k < way.size(); ++k) {
        const std::size_t from = at(way[k]);
        neighbours(scene, way[k], [&](Spot s) {
          const std::size_t to = at(s);
          if (scene.gone[to] != 0 || kind[to] == Plain || fades[to] != 0 || ground.known[to] == 0 || steps[to] > steps[from] || ground.off[to] < ground.off[from]) {
            return;
          }
          for (std::size_t c = 0; c < 3; ++c) {
            if (std::abs(scene.rgb[(to * 3) + c] - scene.rgb[(from * 3) + c]) > kSoft) {
              return;
            }
          }
          fades[to] = 1;
          way.push_back(s);
        });
      }
      std::vector<Spot> rim;
      const auto take = [&](Spot s) {
        if (std::exchange(fades[at(s)], std::uint8_t{0}) != 0) {
          rim.push_back(s);
        }
      };
      everywhere(scene, [&](Spot s, std::size_t i) {
        if (steps[i] == 1) {
          take(s);
        }
      });
      for (std::size_t k = 0; k < rim.size(); ++k) {
        neighbours(scene, rim[k], take);
      }
      if (rim.size() >= kLeastThing) {
        more.insert(more.end(), rim.begin(), rim.end());
      }
    }
  } // namespace

  Hole holeOf(const Mask& mask, Size photo) {
    Hole out;
    if (mask.width <= 0 || mask.height <= 0 || mask.cover.size() != cell(mask.width, 0, mask.height) || photo.width <= 0 || photo.height <= 0) {
      return out;
    }
    // Grown by a few of its pixels each way.
    const int by = std::max(2, std::max(mask.width, mask.height) / 256);
    std::vector<float> grown(mask.cover.size());
    int left = mask.width;
    int top = mask.height;
    int right = 0;
    int bottom = 0;
    for (int y = 0; y < mask.height; ++y) {
      for (int x = 0; x < mask.width; ++x) {
        if (mask.cover[cell(mask.width, x, y)] < 96) {
          continue;
        }
        for (int ny = std::max(0, y - by); ny <= std::min(mask.height - 1, y + by); ++ny) {
          for (int nx = std::max(0, x - by); nx <= std::min(mask.width - 1, x + by); ++nx) {
            if (((nx - x) * (nx - x)) + ((ny - y) * (ny - y)) <= (by * by) + 1) {
              grown[cell(mask.width, nx, ny)] = 1.0F;
              left = std::min(left, nx);
              top = std::min(top, ny);
              right = std::max(right, nx + 1);
              bottom = std::max(bottom, ny + 1);
            }
          }
        }
      }
    }
    if (right <= left) {
      return out;
    }
    const float across = static_cast<float>(mask.width) / static_cast<float>(photo.width);
    const float down = static_cast<float>(mask.height) / static_cast<float>(photo.height);
    out.x = std::max(0, static_cast<int>(static_cast<float>(left - 1) / across));
    out.y = std::max(0, static_cast<int>(static_cast<float>(top - 1) / down));
    out.width = std::min(photo.width, static_cast<int>(std::ceil(static_cast<float>(right + 1) / across))) - out.x;
    out.height = std::min(photo.height, static_cast<int>(std::ceil(static_cast<float>(bottom + 1) / down))) - out.y;
    out.in.resize(cell(out.width, 0, out.height));
    for (int y = 0; y < out.height; ++y) {
      const float my = std::clamp(((static_cast<float>(out.y + y) + 0.5F) * down) - 0.5F, 0.0F, static_cast<float>(mask.height - 1));
      const int y0 = static_cast<int>(my);
      const int y1 = std::min(y0 + 1, mask.height - 1);
      for (int x = 0; x < out.width; ++x) {
        const float mx = std::clamp(((static_cast<float>(out.x + x) + 0.5F) * across) - 0.5F, 0.0F, static_cast<float>(mask.width - 1));
        const int x0 = static_cast<int>(mx);
        const int x1 = std::min(x0 + 1, mask.width - 1);
        const float fx = mx - static_cast<float>(x0);
        const float in = std::lerp(std::lerp(grown[cell(mask.width, x0, y0)], grown[cell(mask.width, x1, y0)], fx),
                                   std::lerp(grown[cell(mask.width, x0, y1)], grown[cell(mask.width, x1, y1)], fx), my - static_cast<float>(y0));
        out.in[cell(out.width, x, y)] = in >= 0.5F ? 1 : 0;
      }
    }
    return out;
  }

  Hole withLooseEnds(Hole hole, const std::uint8_t* rgba, Size photo, std::span<const PatchPtr> patches) {
    if (rgba == nullptr || hole.in.empty() || hole.in.size() != cell(hole.width, 0, hole.height)) {
      return hole;
    }
    constexpr int kWorked = 1024; // pixels of the photo's longer side: more only shows its grain
    constexpr float kReachShare = 0.035F;
    constexpr float kPlainGround = 5.0F; // how far a plain ground may stray from its own mean
    constexpr float kStandsOut = 3.0F;   // times what it strays
    const int longer = std::max(photo.width, photo.height);
    const int step = std::max(1, (longer + (kWorked / 2)) / kWorked);
    const int reach = std::max(8, static_cast<int>(std::lround(static_cast<float>(longer) * kReachShare / static_cast<float>(step))));
    const int left = std::max(0, hole.x - (2 * reach * step));
    const int top = std::max(0, hole.y - (2 * reach * step));
    const Size size{.width = std::min(photo.width, hole.x + hole.width + (2 * reach * step)) - left,
                    .height = std::min(photo.height, hole.y + hole.height + (2 * reach * step)) - top};
    std::vector<std::uint8_t> near(cell(size.width, 0, size.height) * 4);
    for (int y = 0; y < size.height; ++y) {
      std::copy_n(rgba + (cell(photo.width, left, top + y) * 4), static_cast<std::size_t>(size.width) * 4, near.data() + (cell(size.width, 0, y) * 4));
    }
    photo_edit::mend(near.data(), size, left, top, patches);
    const Scene scene = reduced(size.width, size.height, step, [&](int x, int y) {
      const int hx = x + left - hole.x;
      const int hy = y + top - hole.y;
      const bool in = hx >= 0 && hy >= 0 && hx < hole.width && hy < hole.height && hole.in[cell(hole.width, hx, hy)] != 0;
      return std::pair{near.data() + (cell(size.width, x, y) * 4), !in};
    });
    Scene whole = reduced(size.width, size.height, step, [&](int x, int y) { return std::pair{near.data() + (cell(size.width, x, y) * 4), true}; });
    whole.gone = scene.gone;

    const Ground ground = groundOf(scene, reach / 2);
    const std::vector<int> steps = stepsFrom(scene, 1, reach);
    std::vector<std::uint8_t> kind(scene.gone.size(), Plain);
    for (std::size_t i = 0; i < kind.size(); ++i) {
      if (scene.gone[i] == 0 && steps[i] <= reach &&
          (ground.known[i] == 0 || ground.off[i] > std::max(kPlainGround, kStandsOut * std::min(ground.strays[i], kPlainGround)))) {
        kind[i] = ground.known[i] != 0 && ground.strays[i] < kPlainGround ? Odd : Else;
      }
    }
    std::vector<Spot> more;
    addHanging(scene, steps, kind, reach, more);
    if (blurred(whole, steps)) {
      addFading(scene, steps, kind, ground, reach, more);
    }
    if (more.empty()) {
      return hole;
    }

    // One pixel more on each side, as an outline gets.
    const auto [leftmost, rightmost] = std::ranges::minmax(more, {}, &Spot::x);
    const auto [highest, lowest] = std::ranges::minmax(more, {}, &Spot::y);
    const int x0 = std::min(hole.x, std::max(0, left + ((leftmost.x - 1) * step)));
    const int y0 = std::min(hole.y, std::max(0, top + ((highest.y - 1) * step)));
    const int x1 = std::max(hole.x + hole.width, std::min(photo.width, left + ((rightmost.x + 2) * step)));
    const int y1 = std::max(hole.y + hole.height, std::min(photo.height, top + ((lowest.y + 2) * step)));
    Hole out{.x = x0, .y = y0, .width = x1 - x0, .height = y1 - y0, .in = std::vector<std::uint8_t>(cell(x1 - x0, 0, y1 - y0))};
    for (int y = 0; y < hole.height; ++y) {
      std::copy_n(hole.in.data() + cell(hole.width, 0, y), hole.width, out.in.data() + cell(out.width, hole.x - x0, hole.y - y0 + y));
    }
    for (const Spot& s : more) {
      for (int y = std::max(y0, top + ((s.y - 1) * step)); y < std::min(y1, top + ((s.y + 2) * step)); ++y) {
        for (int x = std::max(x0, left + ((s.x - 1) * step)); x < std::min(x1, left + ((s.x + 2) * step)); ++x) {
          out.in[cell(out.width, x - x0, y - y0)] = 1;
        }
      }
    }
    return out;
  }

  Hole holeOf(const Patch& patch) {
    Hole out{.x = patch.x, .y = patch.y, .width = patch.picture.width, .height = patch.picture.height, .in = {}};
    out.in.resize(patch.picture.rgba.size() / 4);
    for (std::size_t i = 0; i < out.in.size(); ++i) {
      out.in[i] = patch.picture.rgba[(i * 4) + 3] != 0 ? 1 : 0;
    }
    return out;
  }

  PatchPtr fill(const std::uint8_t* rgba, Size photo, std::span<const PatchPtr> patches, const Hole& hole, int attempt) {
    if (rgba == nullptr || hole.in.size() != cell(hole.width, 0, hole.height) || hole.x < 0 || hole.y < 0 || hole.x + hole.width > photo.width ||
        hole.y + hole.height > photo.height || std::ranges::none_of(hole.in, [](std::uint8_t in) { return in != 0; })) {
      return nullptr;
    }
    // The photo around the hole: what lies near suits best.
    constexpr float kAround = 1.5F;
    const int margin = std::max({static_cast<int>(static_cast<float>(std::max(hole.width, hole.height)) * kAround),
                                 std::max(photo.width, photo.height) / 15, 48});
    const int left = std::max(0, hole.x - margin);
    const int top = std::max(0, hole.y - margin);
    const Size size{.width = std::min(photo.width, hole.x + hole.width + margin) - left, .height = std::min(photo.height, hole.y + hole.height + margin) - top};
    std::vector<std::uint8_t> near(cell(size.width, 0, size.height) * 4);
    std::vector<std::uint8_t> gone(near.size() / 4);
    for (int y = 0; y < size.height; ++y) {
      std::copy_n(rgba + (cell(photo.width, left, top + y) * 4), static_cast<std::size_t>(size.width) * 4, near.data() + (cell(size.width, 0, y) * 4));
    }
    photo_edit::mend(near.data(), size, left, top, patches);
    std::size_t holes = 0;
    for (int y = 0; y < hole.height; ++y) {
      for (int x = 0; x < hole.width; ++x) {
        const std::uint8_t in = hole.in[cell(hole.width, x, y)];
        gone[cell(size.width, hole.x - left + x, hole.y - top + y)] = in;
        holes += in;
      }
    }

    int scale = 1;
    while (gone.size() / static_cast<std::size_t>(scale * scale) > kMostWorked || holes / static_cast<std::size_t>(scale * scale) > kMostHole) {
      scale *= 2;
    }
    std::vector<Scene> scenes;
    scenes.push_back(reduced(size.width, size.height, scale, [&](int x, int y) {
      const std::size_t at = cell(size.width, x, y);
      // Clear pixels say nothing.
      return std::pair{near.data() + (at * 4), gone[at] == 0};
    }));
    for (int span = std::min(hole.width, hole.height) / scale; span > 6 && std::min(scenes.back().width, scenes.back().height) > 48; span /= 2) {
      const Scene& last = scenes.back();
      scenes.push_back(reduced(last.width, last.height, 2, [&last](int x, int y) { return std::pair{last.at(x, y), last.gone[cell(last.width, x, y)] == 0}; }));
    }

    // At the smallest size it is quick to begin in several ways and with less or more of the photo; the pieces of the best
    // one fit each other best. Another attempt takes the next best.
    std::size_t level = scenes.size() - 1;
    while (level > 0 && !Filler(scenes[level], kAround).possible()) {
      --level;
    }
    if (!Filler(scenes[level], kAround).possible()) {
      return nullptr;
    }
    struct Start {
      float around = 0.0F;
      float unrest = 0.0F;
      std::unique_ptr<Scene> scene; // the filler's own
      std::unique_ptr<Filler> filler;
    };
    std::vector<Start> starts;
    {
      const std::vector<int> these = allGone(scenes[level]);
      flood(scenes[level], these);
      for (unsigned way = 0; way < 9; ++way) {
        static constexpr std::array kReaches{0.5F, 1.0F, kAround};
        starts.push_back({.around = kReaches[way % kReaches.size()], .unrest = 0.0F, .scene = std::make_unique<Scene>(scenes[level]), .filler = nullptr});
      }
      shared(starts.size() * 2048, [&](std::size_t from, std::size_t to, unsigned /*share*/) {
        for (std::size_t way = from / 2048; way < to / 2048; ++way) {
          Start& start = starts[way];
          start.filler = std::make_unique<Filler>(*start.scene, start.around);
          if (!start.filler->possible()) {
            start.unrest = kFar;
            continue;
          }
          if (way >= 3) {
            start.filler->startAnywhere(static_cast<unsigned>(way) * 7919U);
            start.filler->paint(these);
          }
          for (int round = 0; round < 20; ++round) {
            start.filler->search(4, (static_cast<unsigned>(way) * 7919U) + static_cast<unsigned>(round), std::max(start.scene->width, start.scene->height));
            if (start.filler->paint(these) < 0.15F) {
              break;
            }
          }
          start.unrest = start.filler->unrest();
        }
      });
    }
    std::ranges::sort(starts, {}, &Start::unrest);
    // Several ways often end in the same picture: the next one has to look different from those before it.
    const std::vector<int> compared = allGone(scenes[level]);
    const auto apart = [&compared](const Scene& a, const Scene& b) {
      float sum = 0.0F;
      for (const int i : compared) {
        for (std::size_t c = 0; c < 3; ++c) {
          sum += std::abs(a.rgb[(static_cast<std::size_t>(i) * 3) + c] - b.rgb[(static_cast<std::size_t>(i) * 3) + c]);
        }
      }
      return sum / static_cast<float>(compared.size() * 3);
    };
    for (std::size_t to = 1; to < starts.size(); ++to) {
      std::size_t next = to;
      float furthest = -1.0F;
      for (std::size_t i = to; i < starts.size(); ++i) {
        float least = kFar;
        for (std::size_t before = 0; before < to; ++before) {
          least = std::min(least, apart(*starts[i].scene, *starts[before].scene));
        }
        constexpr float kDifferent = 6.0F;
        if (least >= kDifferent && starts[i].filler->possible()) {
          next = i;
          break;
        }
        if (least > furthest) {
          furthest = least;
          next = i;
        }
      }
      std::rotate(starts.begin() + static_cast<std::ptrdiff_t>(to), starts.begin() + static_cast<std::ptrdiff_t>(next), starts.begin() + static_cast<std::ptrdiff_t>(next) + 1);
    }
    Start& start = starts[static_cast<std::size_t>(attempt) % starts.size()];
    if (!start.filler->possible()) {
      return nullptr;
    }
    const float around = start.around;
    std::unique_ptr<Filler> filler = std::move(start.filler);
    const auto seam = [&](Scene& scene, Filler& with, const std::vector<int>& these) {
      Box box{.left = scene.width, .top = scene.height, .right = 0, .bottom = 0};
      for (const int i : these) {
        box = {.left = std::min(box.left, i % scene.width), .top = std::min(box.top, i / scene.width), .right = std::max(box.right, (i % scene.width) + 1),
               .bottom = std::max(box.bottom, (i / scene.width) + 1)};
      }
      // The rim painted by the same pieces, for the difference.
      std::vector<int> rim;
      for (int y = std::max(0, box.top - 1); y < std::min(scene.height, box.bottom + 1); ++y) {
        for (int x = std::max(0, box.left - 1); x < std::min(scene.width, box.right + 1); ++x) {
          if (scene.gone[cell(scene.width, x, y)] == 0) {
            rim.push_back(static_cast<int>(cell(scene.width, x, y)));
          }
        }
      }
      const std::vector<float> before = scene.rgb;
      with.paint(rim);
      const std::vector<float> after = std::exchange(scene.rgb, before);
      const auto colourAt = [&scene](const std::vector<float>& from, int x, int y) {
        const std::size_t at = cell(scene.width, x, y) * 3;
        return std::array{from[at], from[at + 1], from[at + 2]};
      };
      const auto inPiece = [&](int px, int py, int x, int y, std::array<float, 3>& sum, float sign) {
        const Spot s = with.source(px, py);
        const float* colour = before.data() + (cell(scene.width, std::clamp(s.x + x - px, 0, scene.width - 1), std::clamp(s.y + y - py, 0, scene.height - 1)) * 3);
        for (std::size_t c = 0; c < 3; ++c) {
          sum[c] += sign * colour[c] / 2.0F;
        }
      };
      close(
          box, scene.width, scene.height, scene.gone,
          [&](int x, int y, std::array<float, 3>& colour) {
            colour = colourAt(after, x, y);
            return scene.gone[cell(scene.width, x, y)] != 0 || (x >= kReach && y >= kReach && x < scene.width - kReach && y < scene.height - kReach);
          },
          [&](int x, int y) { return colourAt(before, x, y); },
          [&](int x, int y, int nx, int ny) {
            std::array<float, 3> sum{};
            for (const auto& [px, py] : {std::pair{x, y}, std::pair{nx, ny}}) {
              inPiece(px, py, x, y, sum, 1.0F);
              inPiece(px, py, nx, ny, sum, -1.0F);
            }
            return sum;
          },
          [&](int x, int y, const std::array<float, 3>& colour) {
            std::ranges::copy(colour, scene.rgb.begin() + static_cast<std::ptrdiff_t>(cell(scene.width, x, y) * 3));
          });
    };
    if (level == 0) {
      seam(*start.scene, *filler, compared);
      scenes[0] = *start.scene;
    }
    while (level-- > 0) {
      Scene& scene = scenes[level];
      const std::vector<int> these = allGone(scene);
      flood(scene, these);
      auto next = std::make_unique<Filler>(scene, around);
      if (!next->possible()) {
        return nullptr;
      }
      next->startFrom(*filler);
      next->paint(these, 3.0F);
      const int rounds = level > 1 ? 10 : level == 1 ? 6 : 3;
      const int widest = level > 1 ? std::max(scene.width, scene.height) : std::max(8, std::min(scene.width, scene.height) / 8);
      for (int round = 0; round < rounds; ++round) {
        next->search(level > 1 ? 4 : 2, (static_cast<unsigned>(attempt) * 7919U) + (static_cast<unsigned>(level) * 1000U) + static_cast<unsigned>(round), widest);
        if (next->paint(these, level > 1 ? 9.0F : 3.0F) < 0.15F) {
          break;
        }
      }
      if (level <= 2) {
        seam(scene, *next, these);
      }
      filler = std::move(next);
    }

    auto out = std::make_shared<Patch>(Patch{.x = hole.x, .y = hole.y, .attempt = attempt,
                                             .picture = {.rgba = std::vector<std::uint8_t>(hole.in.size() * 4), .width = hole.width, .height = hole.height}});
    const auto put = [&](int x, int y, const std::array<float, 3>& colour) {
      std::uint8_t* to = out->picture.rgba.data() + (cell(hole.width, x - (hole.x - left), y - (hole.y - top)) * 4);
      for (std::size_t c = 0; c < 3; ++c) {
        to[c] = static_cast<std::uint8_t>(std::clamp(colour[c] + 0.5F, 0.0F, 255.0F));
      }
      to[3] = 255;
    };
    const Scene& base = scenes.front();
    if (scale == 1) {
      for (const int i : allGone(base)) {
        const float* colour = base.rgb.data() + (static_cast<std::size_t>(i) * 3);
        put(i % base.width, i / base.width, {colour[0], colour[1], colour[2]});
      }
      return out;
    }
    // The photo's own pixels from where the pieces came: each from the pieces around it, the nearest and best first.
    const auto one = static_cast<float>(scale);
    const auto pixel = [&](int x, int y) {
      const std::uint8_t* p = near.data() + (cell(size.width, std::clamp(x, 0, size.width - 1), std::clamp(y, 0, size.height - 1)) * 4);
      return std::array{static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2])};
    };
    const auto painted = [&](int x, int y, std::array<float, 3>& colour) {
      const float bx = ((static_cast<float>(x) + 0.5F) / one) - 0.5F;
      const float by = ((static_cast<float>(y) + 0.5F) / one) - 0.5F;
      std::array<float, 3> sum{};
      float all = 0.0F;
      const int cx = static_cast<int>(std::lround(bx));
      const int cy = static_cast<int>(std::lround(by));
      for (int py = std::max(kReach, cy - 1); py <= std::min(base.height - kReach - 1, cy + 1); ++py) {
        for (int px = std::max(kReach, cx - 1); px <= std::min(base.width - kReach - 1, cx + 1); ++px) {
          const Spot s = filler->source(px, py);
          const int sx = x + ((s.x - px) * scale);
          const int sy = y + ((s.y - py) * scale);
          if (sx < 0 || sy < 0 || sx >= size.width || sy >= size.height || gone[cell(size.width, sx, sy)] != 0) {
            continue;
          }
          const float dx = static_cast<float>(px) - bx;
          const float dy = static_cast<float>(py) - by;
          const float weight = std::exp(-((dx * dx) + (dy * dy)) * 3.0F) + 1e-6F;
          const auto from = pixel(sx, sy);
          for (std::size_t c = 0; c < 3; ++c) {
            sum[c] += weight * from[c];
          }
          all += weight;
        }
      }
      const float* coarse = base.at(x / scale, y / scale);
      for (std::size_t c = 0; c < 3; ++c) {
        colour[c] = all > 0.0F ? sum[c] / all : coarse[c];
      }
      return true;
    };
    close({.left = hole.x - left, .top = hole.y - top, .right = hole.x - left + hole.width, .bottom = hole.y - top + hole.height}, size.width, size.height, gone,
          painted, pixel,
          [&](int x, int y, int nx, int ny) {
            std::array<float, 3> sum{};
            for (const auto& [px, py] : {std::pair{x / scale, y / scale}, std::pair{nx / scale, ny / scale}}) {
              const Spot s = filler->source(std::clamp(px, kReach, base.width - kReach - 1), std::clamp(py, kReach, base.height - kReach - 1));
              const auto here = pixel(x + ((s.x - px) * scale), y + ((s.y - py) * scale));
              const auto there = pixel(nx + ((s.x - px) * scale), ny + ((s.y - py) * scale));
              for (std::size_t c = 0; c < 3; ++c) {
                sum[c] += (here[c] - there[c]) / 2.0F;
              }
            }
            return sum;
          },
          put);
    return out;
  }

  Mask maskOf(const Patch& patch, Size photo) {
    const Size size = photo_parts::maskSize(photo);
    Mask out{.width = size.width, .height = size.height, .cover = std::vector<std::uint8_t>(cell(size.width, 0, size.height))};
    const auto middle = [](int i, int parts, int side) { return static_cast<int>((static_cast<float>(i) + 0.5F) * static_cast<float>(side) / static_cast<float>(parts)); };
    for (int y = 0; y < size.height; ++y) {
      const int py = middle(y, size.height, photo.height) - patch.y;
      if (py < 0 || py >= patch.picture.height) {
        continue;
      }
      for (int x = 0; x < size.width; ++x) {
        const int px = middle(x, size.width, photo.width) - patch.x;
        if (px >= 0 && px < patch.picture.width) {
          out.cover[cell(size.width, x, y)] = patch.picture.rgba[(cell(patch.picture.width, px, py) * 4) + 3];
        }
      }
    }
    return out;
  }

} // namespace photo_fill
