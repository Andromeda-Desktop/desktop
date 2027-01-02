#pragma once

#include "protocols/glass_material.h"
#include "protocols/glass_role.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

// When a change of the backdrop reaches what stands on it: the ink of glass (InkHold), and the brightness that a bare bar
// picks its ink from (BareStream).
namespace adapt {

  using Clock = std::chrono::steady_clock;

  // What the client reads: the value as wl_fixed carries it (1/256 steps).
  [[nodiscard]] inline float onWire(float value) noexcept { return std::round(value * 256.0F) / 256.0F; }

  // The backdrop brightness a surface with no glass receives (dsk_surface_v1.backdrop_luminance). Its client takes
  // glass::bareInk of every value, and the stream takes the same of what it sent, so it knows the client's ink.
  struct BareStream {
    std::optional<float> sent;
    // The backdrop asks for the other ink since then; one sample that does not drops it, and so does motion.
    std::optional<Clock::time_point> flipSince;

    void deliver(float value) noexcept {
      sent = onWire(value);
      flipSince.reset();
    }
  };

  // How long a backdrop must ask for the other ink. Close to the flip point a video crosses it all the time, so there it
  // must stay across for longer; a wallpaper does, and gets its own ink whatever was behind the bar before.
  inline constexpr int kBareNearHoldMs = 1000;
  [[nodiscard]] inline int bareHoldMs(float value, float flip) noexcept {
    return std::abs(value - flip) > glass::kAdaptDeadband ? glass::kAdaptFlipHoldMs : kBareNearHoldMs;
  }

  // Whether `next` goes to the client now: the first value and a visible step that keeps the ink at once, a value that
  // changes the ink once every sample asked for it for bareHoldMs. Nothing goes while `moving` (the surface or its
  // backdrop). `dueMs` gets the ms until a value that waits needs another look. The caller sends `next` and calls
  // deliver() when this returns true.
  [[nodiscard]] inline bool due(BareStream& stream, float next, float flip, bool moving, Clock::time_point now, int& dueMs) {
    if (!stream.sent) {
      return true;
    }
    const float value = onWire(next);
    const bool flips = glass::bareInk(value, flip) != glass::bareInk(*stream.sent, flip);
    const bool steps = std::abs(value - *stream.sent) >= glass::kAdaptDeadband;
    if (!flips) {
      stream.flipSince.reset();
    }
    if (!flips && !steps) {
      return false;
    }
    int left = 0;
    if (moving) {
      constexpr int kMovingRecheckMs = 16;
      stream.flipSince.reset();
      left = kMovingRecheckMs;
    } else if (flips) {
      if (!stream.flipSince) {
        stream.flipSince = now;
      }
      const auto held = std::chrono::duration_cast<std::chrono::milliseconds>(now - *stream.flipSince).count();
      left = bareHoldMs(value, flip) - static_cast<int>(held);
    }
    if (left <= 0) {
      return true;
    }
    dueMs = dueMs == 0 ? left : std::min(dueMs, left);
    return false;
  }

  // The darkest and the brightest part of the backdrop a surface with no glass receives (dsk_surface_v1.backdrop_range).
  struct RangeStream {
    std::optional<std::pair<float, float>> sent;
    std::optional<Clock::time_point> offSince; // less than a step away from what was sent

    void deliver(float darkest, float brightest) noexcept {
      sent = {onWire(darkest), onWire(brightest)};
      offSince.reset();
    }
  };

  // The client answers with a strength that grows from nothing, so a step goes at once; a slide shows neither of the two
  // backdrops it joins, so nothing goes while `moving`. Less than a step goes after kRangeRestMs, so the client ends with
  // the exact range of a wallpaper and a video below the step costs it two looks a second.
  inline constexpr float kRangeStep = 0.02F;
  inline constexpr int kRangeRestMs = 500;
  [[nodiscard]] inline bool
  due(RangeStream& stream, float darkest, float brightest, bool moving, Clock::time_point now, int& dueMs) {
    if (!stream.sent) {
      return true;
    }
    const float off =
        std::max(std::abs(onWire(darkest) - stream.sent->first), std::abs(onWire(brightest) - stream.sent->second));
    if (off == 0.0F) {
      stream.offSince.reset();
      return false;
    }
    if (off < kRangeStep && !moving) {
      if (!stream.offSince) {
        stream.offSince = now;
      }
      const int left = kRangeRestMs
          - static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now - *stream.offSince).count());
      if (left <= 0) {
        return true;
      }
      dueMs = dueMs == 0 ? left : std::min(dueMs, left);
      return false;
    }
    if (moving) {
      constexpr int kMovingRecheckMs = 16;
      dueMs = dueMs == 0 ? kMovingRecheckMs : std::min(dueMs, kMovingRecheckMs);
      return false;
    }
    return true;
  }

  // Part of a group's backdrop: a brightness, and the area that shows it.
  struct Patch {
    float brightness;
    float area;
  };

  // The brightness that four fifths of the patches' area exceed (glass::nextInk). Sorts `patches`.
  [[nodiscard]] inline float brightOver(std::vector<Patch>& patches) {
    std::ranges::sort(patches, {}, &Patch::brightness);
    float total = 0.0F;
    for (const Patch& patch : patches) {
      total += patch.area;
    }
    float below = 0.0F;
    for (const Patch& patch : patches) {
      below += patch.area;
      if (below > total * 0.2F) {
        return patch.brightness;
      }
    }
    return 0.0F;
  }

  // Motion restarts the hold, so a sample from the middle of a slide never flips the ink as the slide ends.
  class InkHold {
  public:
    static constexpr int kInkRestMs = 1000;

    [[nodiscard]] glass::Ink ink() const noexcept { return m_ink; }
    [[nodiscard]] bool decided() const noexcept { return m_decided; }
    [[nodiscard]] bool held() const noexcept { return m_since.has_value(); }
    // The ink is a guess: nothing was measured yet, or not since the glass went out of sight.
    [[nodiscard]] bool guesses() const noexcept { return !m_decided || m_unseen; }

    // The glass is out of sight. It keeps its ink as a guess, and the first look after it comes back decides.
    void leave() noexcept {
      m_unseen = true;
      m_since.reset();
      m_flipped.reset();
    }

    // Takes `ink` with no hold: a remembered workspace, or a role that does not follow its backdrop.
    void take(glass::Ink ink) noexcept {
      m_ink = ink;
      m_decided = true;
      m_since.reset();
    }

    // Decides at once.
    void see(float bright) noexcept {
      take(glass::nextInk(m_ink, bright));
      m_unseen = false;
    }

    // Returns true when the ink changed or was decided for the first time, also since leave(). `dueMs` gets the ms until
    // a held flip needs another look.
    [[nodiscard]] bool measure(float bright, bool moving, Clock::time_point now, int& dueMs) {
      return ask(glass::nextInk(m_ink, bright), moving, now, dueMs);
    }

    // The same for a backdrop that asks for `to`, which takes it once it asked for `holdMs`.
    [[nodiscard]] bool
    ask(glass::Ink to, bool moving, Clock::time_point now, int& dueMs, int holdMs = glass::kAdaptFlipHoldMs) {
      if (guesses()) {
        take(to);
        m_unseen = false;
        return true;
      }
      if (to == m_ink) {
        m_since.reset();
        return false;
      }
      if (moving) {
        constexpr int kMovingRecheckMs = 16;
        m_since.reset();
        dueMs = dueMs == 0 ? kMovingRecheckMs : std::min(dueMs, kMovingRecheckMs);
        return false;
      }
      if (!m_since) {
        m_since = now;
      }
      const auto ms = [now](Clock::time_point from) {
        return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now - from).count());
      };
      int left = holdMs - ms(*m_since);
      if (m_flipped) {
        left = std::max(left, kInkRestMs - ms(*m_flipped));
      }
      if (left > 0) {
        dueMs = dueMs == 0 ? left : std::min(dueMs, left);
        return false;
      }
      take(to);
      m_flipped = now;
      return true;
    }

  private:
    glass::Ink m_ink = glass::Ink::White;
    bool m_decided = false;
    bool m_unseen = false;
    std::optional<Clock::time_point> m_since;
    std::optional<Clock::time_point> m_flipped;
  };

} // namespace adapt
