#pragma once

#include "settings/frame_limits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace andromeda {

  // When a game with a frame limit may start its next frame.
  //
  // The compositor paces a game with what every client already waits for: its frame callback and its free buffers. Both
  // are held until the time this gives, so any game can be limited without the game's help, and the newest frame is
  // never held: it shows as soon as it is drawn.
  //
  // Pure: times are CLOCK_MONOTONIC in nanoseconds and the caller owns the timer.
  class FramePace {
  public:
    // After the vblank: the display has taken the last frame by then, and the game gets the whole time to the next one.
    static constexpr uint64_t kAfterVblank = 500'000;
    // A limit this close to a whole part of the refresh rate is meant to be that part.
    static constexpr double kSameRate = 0.01;

    // The display the game is on. `refreshNs` is 0 with a variable refresh rate, where there is nothing to line up with.
    struct Display {
      uint64_t refreshNs = 0;
      uint64_t vblankNs = 0; // any past one
    };

    explicit FramePace(double framesPerSecond)
        : m_periodNs(static_cast<uint64_t>(std::llround(1e9 / std::clamp(framesPerSecond, kLeastFrameLimit, kMostFrameLimit)))) {}

    // The game committed a frame now: the time from which it may draw another one after it.
    [[nodiscard]] uint64_t frame(uint64_t nowNs, const Display& display) {
      const uint64_t whole = wholeRefreshes(display);
      const uint64_t every = whole != 0 ? whole : m_periodNs;
      // A game that is late keeps its rhythm, and `at` has passed already. One that is a whole frame late starts a new
      // one, or it would run faster than the limit to catch up.
      uint64_t at = m_lastNs != 0 && nowNs < m_lastNs + 2 * every ? m_lastNs + every : nowNs;
      if (whole != 0) {
        at = afterVblank(at, display);
      }
      m_lastNs = at;
      return at;
    }

  private:
    // The period as whole refreshes of the display, or 0 when the limit is no whole part of its rate.
    [[nodiscard]] uint64_t wholeRefreshes(const Display& display) const {
      if (display.refreshNs == 0 || display.vblankNs == 0) {
        return 0;
      }
      const double parts = static_cast<double>(m_periodNs) / static_cast<double>(display.refreshNs);
      const double whole = std::round(parts);
      return whole >= 1.0 && std::abs(parts - whole) <= kSameRate * whole ? static_cast<uint64_t>(whole) * display.refreshNs : 0;
    }

    [[nodiscard]] static uint64_t afterVblank(uint64_t at, const Display& display) {
      const uint64_t phase = display.vblankNs + kAfterVblank;
      if (at <= phase) {
        return at;
      }
      return phase + (at - phase + display.refreshNs / 2) / display.refreshNs * display.refreshNs;
    }

    uint64_t m_periodNs;
    uint64_t m_lastNs = 0;
  };

  // The last frames of a game, for its frame rate and its 1% low: the rate of its slowest hundredth, which is what a
  // stutter feels like while the average still looks good.
  class FrameTimes {
  public:
    static constexpr uint64_t kSecond = 1'000'000'000;
    static constexpr uint64_t kLowSpan = 10 * kSecond;
    // A longer pause is a menu, a loading screen or a window behind another one, not a slow frame.
    static constexpr uint64_t kPause = kSecond;

    struct Rates {
      double now = 0.0;                  // over the last second
      std::optional<double> onePercent;  // over the last ten; none while there are fewer than 100 frames
    };

    void add(uint64_t nowNs) {
      m_at[m_count % m_at.size()] = nowNs;
      ++m_count;
    }

    [[nodiscard]] Rates rates(uint64_t nowNs) const {
      Rates out;
      std::vector<uint64_t> lengths;
      const std::size_t kept = std::min(m_count, m_at.size());
      uint64_t firstNs = 0;
      uint64_t lastNs = 0;
      std::size_t inSecond = 0;
      for (std::size_t back = 0; back < kept; ++back) {
        const uint64_t at = m_at[(m_count - 1 - back) % m_at.size()];
        if (at + kLowSpan < nowNs) {
          break;
        }
        if (at + kSecond >= nowNs) {
          lastNs = std::max(lastNs, at);
          firstNs = at;
          ++inSecond;
        }
        if (back + 1 < kept) {
          const uint64_t before = m_at[(m_count - 2 - back) % m_at.size()];
          if (at - before < kPause) {
            lengths.push_back(at - before);
          }
        }
      }
      if (inSecond >= 2 && lastNs > firstNs) {
        out.now = static_cast<double>(inSecond - 1) * 1e9 / static_cast<double>(lastNs - firstNs);
      }
      if (lengths.size() >= 100) {
        const std::size_t slow = lengths.size() / 100;
        std::ranges::nth_element(lengths, lengths.begin() + static_cast<std::ptrdiff_t>(slow - 1), std::greater<>{});
        double total = 0.0;
        for (std::size_t i = 0; i < slow; ++i) {
          total += static_cast<double>(lengths[i]);
        }
        out.onePercent = 1e9 * static_cast<double>(slow) / total;
      }
      return out;
    }

    // The slowest frame in each tenth of the last ten seconds, in milliseconds, oldest first: the line in which a
    // stutter stands out however short it was. 0 where no frame ended.
    static constexpr std::size_t kSlices = 100;
    [[nodiscard]] std::array<float, kSlices> slowest(uint64_t nowNs) const {
      std::array<float, kSlices> out{};
      const std::size_t kept = std::min(m_count, m_at.size());
      for (std::size_t back = 0; back + 1 < kept; ++back) {
        const uint64_t at = m_at[(m_count - 1 - back) % m_at.size()];
        if (at + kLowSpan <= nowNs) {
          break;
        }
        const uint64_t before = m_at[(m_count - 2 - back) % m_at.size()];
        if (at > nowNs || at - before >= kPause) {
          continue;
        }
        float& slice = out[kSlices - 1 - static_cast<std::size_t>((nowNs - at) / (kLowSpan / kSlices))];
        slice = std::max(slice, static_cast<float>(at - before) / 1e6F);
      }
      return out;
    }

  private:
    std::array<uint64_t, 4096> m_at{}; // ten seconds at 400 frames a second
    std::size_t m_count = 0;
  };

} // namespace andromeda
