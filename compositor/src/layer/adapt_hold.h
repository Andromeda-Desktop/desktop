#pragma once

#include "protocols/glass_material.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>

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

} // namespace adapt
