#pragma once

#include "protocols/glass_material.h"
#include "protocols/glass_role.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <vector>

// The backdrop values one adaptive glass client receives (its surface luminance, or one shape's): which reach it, and
// when. The client runs glass::compactTone over every value it receives; the stream runs the same over what it sent, so
// it knows the client's ink tone instead of guessing it from the last value.
namespace adapt {

  using Clock = std::chrono::steady_clock;

  // What the client reads: the value as wl_fixed carries it (1/256 steps).
  [[nodiscard]] inline float onWire(float value) noexcept { return std::round(value * 256.0F) / 256.0F; }

  template <typename T> struct Stream {
    std::optional<T> sent;
    glass::Tone tone = glass::Tone::Scheme;
    // The backdrop has crossed toward `to` since `since`; a move back to the client's tone drops it.
    struct Flip {
      glass::Tone to;
      Clock::time_point since;
    };
    std::optional<Flip> flip;

    void deliver(const T& value, float mean) {
      sent = value;
      tone = glass::compactTone(tone, onWire(mean));
      flip.reset();
    }
  };

  // Whether `next` (whose ink-deciding value is `mean`) goes to the client now. The first value and a move that keeps
  // the client's tone go at once; a tone flip goes glass::kAdaptFlipHoldMs after the backdrop first crossed toward that
  // tone, with the latest value, so a backdrop that keeps moving the same way flips on time and a one-probe spike does
  // not flip. Nothing goes while `sliding` (the glass or its backdrop in motion). `dueMs` gets the ms until a held flip
  // needs another look. The caller sends `next` and calls deliver() when this returns true.
  template <typename T, typename Near>
  [[nodiscard]] bool due(Stream<T>& stream, const T& next, float mean, Near near, bool sliding, Clock::time_point now,
                         int& dueMs) {
    if (!stream.sent) {
      return true;
    }
    const glass::Tone to = glass::compactTone(stream.tone, onWire(mean));
    if (to == stream.tone) {
      stream.flip.reset();
      return !sliding && !near(*stream.sent, next);
    }
    if (!stream.flip || stream.flip->to != to) {
      stream.flip = typename Stream<T>::Flip{.to = to, .since = now};
    }
    const auto held = std::chrono::duration_cast<std::chrono::milliseconds>(now - stream.flip->since).count();
    if (!sliding && held >= glass::kAdaptFlipHoldMs) {
      return true;
    }
    constexpr int kSlideRecheckMs = 16;
    const int left = sliding ? kSlideRecheckMs : glass::kAdaptFlipHoldMs - static_cast<int>(held);
    dueMs = dueMs == 0 ? left : std::min(dueMs, left);
    return false;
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
      const glass::Ink to = glass::nextInk(m_ink, bright);
      if (guesses()) {
        see(bright);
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
      int left = glass::kAdaptFlipHoldMs - ms(*m_since);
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
