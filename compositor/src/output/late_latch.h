#pragma once

#include <algorithm>
#include <cstdint>
#include <drm_fourcc.h>
#include <optional>
#include <utility>

namespace andromeda {

  // When to take a scanned-out fullscreen client's newest frame on a fixed refresh rate.
  //
  // Committing at the start of a refresh shows the frame that was newest then, a whole refresh before it is visible. A
  // game without a frame limit draws newer ones meanwhile that are never seen in time: its commit waits until just
  // before the next vblank. A client that follows frame callbacks has one frame a refresh, so its commit goes out at
  // once and only the callbacks wait until then: sent with the commit, they would start a frame that waits almost two
  // refreshes. A client slower than the display never waits: the commit that shows its frame already follows it at once.
  //
  // Pure: times are CLOCK_MONOTONIC in nanoseconds and the caller owns the timer.
  class LateLatch {
  public:
    // Frames counted over this many refreshes decide whether the client fills every refresh.
    static constexpr uint64_t kWindow = 32;
    static constexpr double kEngageRate = 0.9;
    static constexpr double kReleaseRate = 0.8;
    // From this many frames a refresh the client overtakes the display, and its newest frame is worth waiting for.
    static constexpr double kOvertakeRate = 1.1;
    static constexpr double kFollowRate = 1.05;

    enum class Take {
      Now,   // the frame and its callbacks
      Early, // the frame; its callbacks at `atNs`
      Hold,  // nothing before `atNs`
    };
    struct Plan {
      Take take = Take::Now;
      uint64_t atNs = 0;
    };
    // How long before the vblank the commit goes out. It has to reach the hardware before the vblank starts: an HD 520
    // needs 3.5 ms, and a late frame is seen where 2 ms more of delay is not. A short refresh gets a quarter of itself.
    // Each missed vblank widens it.
    static constexpr uint64_t kMargin = 4'000'000;
    static constexpr uint64_t kMarginStep = 500'000;
    static constexpr uint64_t kMarginMax = 6'000'000;
    [[nodiscard]] static constexpr uint64_t startMargin(uint64_t refreshNs) {
      return refreshNs == 0 ? kMargin : std::min(kMargin, refreshNs / 4);
    }
    // A display that still misses at the widest margin draws as before for this long.
    static constexpr uint64_t kPause = 30'000'000'000;
    // The vblank prediction drifts with the age of the last one.
    static constexpr uint64_t kStale = 100'000'000;

    // Counts the client's frames: `frames` is a running total for `source`. A new source starts over.
    void observe(const void* source, uint64_t frames, uint64_t nowNs, uint64_t refreshNs, uint32_t scanoutFormat) {
      // The HD 520 fullscreen loop-seam regression was measured on a YUYV plane at one frame per refresh.
      // Keep that format on the overtaking-only path. A game in an RGB buffer still gets its paced callbacks.
      const bool overtakingOnly = scanoutFormat == DRM_FORMAT_YUYV || scanoutFormat == DRM_FORMAT_INVALID;
      if (source != m_source || refreshNs != m_refreshNs || frames < m_windowFrames
          || overtakingOnly != m_overtakingOnly) {
        m_overtakingOnly = overtakingOnly;
        // The margin is what the display needs, whoever draws: only another refresh rate starts it over.
        if (refreshNs != m_refreshNs) {
          m_margin = startMargin(refreshNs);
        }
        m_source = source;
        m_refreshNs = refreshNs;
        m_engaged = false;
        m_overtakes = false;
        m_frames = frames;
        m_takenFrames.reset();
        m_pausedUntil = 0;
        startWindow(frames, nowNs);
        return;
      }
      m_frames = frames;
      if (refreshNs == 0 || nowNs < m_windowStart + kWindow * refreshNs) {
        return;
      }
      const double rate = static_cast<double>(frames - m_windowFrames) * static_cast<double>(refreshNs)
          / static_cast<double>(nowNs - m_windowStart);
      m_overtakes = rate > (m_overtakes ? kFollowRate : kOvertakeRate);
      m_engaged = m_overtakes || (!overtakingOnly && rate > (m_engaged ? kReleaseRate : kEngageRate));
      startWindow(frames, nowNs);
    }

    // What to do with a frame event. `clientWaits`: the client draws its next frame only after we answer this one, so
    // none is worth waiting for; without that, a frame taken now would leave every later one a refresh behind.
    [[nodiscard]] Plan plan(uint64_t nowNs, uint64_t lastPresentNs, bool clientWaits) {
      const uint64_t at = holdUntil(nowNs, lastPresentNs);
      if (at == 0) {
        return {};
      }
      if (!clientWaits || m_overtakes || m_takenFrames == m_frames) {
        return {.take = Take::Hold, .atNs = at};
      }
      m_aim = 0;
      return {.take = Take::Early, .atNs = at};
    }

    // The instant to wait for before taking a frame, or 0 to take it now.
    [[nodiscard]] uint64_t holdUntil(uint64_t nowNs, uint64_t lastPresentNs) {
      m_aim = 0;
      if (!m_engaged || m_refreshNs == 0 || nowNs < m_pausedUntil || lastPresentNs == 0
          || nowNs > lastPresentNs + kStale) {
        return 0;
      }
      const uint64_t elapsed = nowNs > lastPresentNs ? nowNs - lastPresentNs : 0;
      const uint64_t vblank = lastPresentNs + (elapsed / m_refreshNs + 1) * m_refreshNs;
      if (nowNs + m_margin >= vblank) {
        return 0; // no newer frame to wait for in this refresh
      }
      m_aim = vblank;
      return vblank - m_margin;
    }

    // The frame that is newest now is about to be built.
    void taking() { m_taking = m_frames; }

    // The frame taken last went to the display.
    void committed() {
      m_expected = std::exchange(m_aim, 0);
      m_takenFrames = m_taking;
    }

    // The display showed a frame at `whenNs`.
    void presented(uint64_t whenNs) {
      const uint64_t expected = std::exchange(m_expected, 0);
      if (expected == 0) {
        return;
      }
      if (whenNs <= expected + m_refreshNs / 2) {
        m_lateRun = 0;
        return;
      }
      ++m_missed;
      if (whenNs > std::exchange(m_lateAt, whenNs) + kWindow * m_refreshNs) {
        m_lateRun = 0;
      }
      // One late frame can be the client's, a buffer it was still drawing: only two in a row are the display's.
      if (++m_lateRun < 2) {
        return;
      }
      m_lateRun = 0;
      if (m_margin >= std::min(kMarginMax, m_refreshNs / 2)) {
        m_pausedUntil = whenNs + kPause;
        m_margin = startMargin(m_refreshNs);
      } else {
        m_margin += kMarginStep;
      }
    }

    // No client to hold for. What was learned about the display stays.
    void reset() {
      const uint64_t missed = m_missed;
      const uint64_t margin = m_margin;
      const uint64_t refreshNs = m_refreshNs;
      *this = {};
      m_missed = missed;
      m_margin = margin;
      m_refreshNs = refreshNs;
    }

    [[nodiscard]] bool engaged() const { return m_engaged; }
    [[nodiscard]] bool overtakes() const { return m_overtakes; }
    [[nodiscard]] uint64_t margin() const { return m_margin; }
    // Vblanks a held frame did not make.
    [[nodiscard]] uint64_t missed() const { return m_missed; }

  private:
    void startWindow(uint64_t frames, uint64_t nowNs) {
      m_windowFrames = frames;
      m_windowStart = nowNs;
    }

    const void* m_source = nullptr;
    uint64_t m_refreshNs = 0;
    uint64_t m_windowFrames = 0;
    uint64_t m_windowStart = 0;
    uint64_t m_margin = kMargin;
    uint64_t m_aim = 0;      // the vblank the running hold is for
    uint64_t m_expected = 0; // the vblank a held, committed frame should show at
    uint64_t m_pausedUntil = 0;
    uint64_t m_missed = 0;
    unsigned m_lateRun = 0; // held frames in a row that showed late
    uint64_t m_lateAt = 0;  // when the last of them showed
    bool m_engaged = false;
    bool m_overtakes = false;
    bool m_overtakingOnly = false;
    uint64_t m_frames = 0; // the client's frames at the last event
    uint64_t m_taking = 0; // the same when the last build began
    std::optional<uint64_t> m_takenFrames; // the same at the last commit
  };

} // namespace andromeda
