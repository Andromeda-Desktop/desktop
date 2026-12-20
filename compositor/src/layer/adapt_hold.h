#pragma once

#include "protocols/glass_material.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>

// The backdrop values one adaptive glass client receives (its surface luminance, or one shape's): which reach it, and
// when. The client runs glass::inkOver over every darkest value it receives; the stream runs the same over what it
// sent, so it knows the client's ink instead of guessing it from the last value.
namespace adapt {

  using Clock = std::chrono::steady_clock;

  // What the client reads: the value as wl_fixed carries it (1/256 steps).
  [[nodiscard]] inline float onWire(float value) noexcept { return std::round(value * 256.0F) / 256.0F; }

  template <typename T> struct Stream {
    std::optional<T> sent;
    std::optional<glass::Ink> ink;
    // The backdrop has crossed toward `to` since `since`; a move back to the client's ink drops it.
    struct Flip {
      glass::Ink to;
      Clock::time_point since;
    };
    std::optional<Flip> flip;

    void deliver(const T& value, float darkest) {
      sent = value;
      ink = glass::inkOver(ink, onWire(darkest));
      flip.reset();
    }
  };

  // Whether `next` (whose darkest part is `darkest`) goes to the client now. The first value and a move that keeps the
  // client's ink go at once (a move within `near` not at all); an ink flip goes glass::kInkFlipHoldMs after the
  // backdrop first crossed toward that ink, with the latest value, so a one-probe spike never flips. Nothing goes while
  // `sliding` (the glass or its backdrop in motion); `dueMs` gets the ms until a held value needs another look. The
  // caller sends `next` and calls deliver() when this returns true.
  template <typename T, typename Near>
  [[nodiscard]] bool due(Stream<T>& stream, const T& next, float darkest, Near near, bool sliding, Clock::time_point now,
                         int& dueMs) {
    constexpr int kSlideRecheckMs = 16;
    if (!stream.sent) {
      return true;
    }
    const glass::Ink to = glass::inkOver(stream.ink, onWire(darkest));
    if (to == stream.ink) {
      stream.flip.reset();
      if (near(*stream.sent, next)) {
        return false;
      }
      if (sliding) {
        dueMs = dueMs == 0 ? kSlideRecheckMs : std::min(dueMs, kSlideRecheckMs);
        return false;
      }
      return true;
    }
    if (!stream.flip || stream.flip->to != to) {
      stream.flip = typename Stream<T>::Flip{.to = to, .since = now};
    }
    const auto held = std::chrono::duration_cast<std::chrono::milliseconds>(now - stream.flip->since).count();
    if (!sliding && held >= glass::kInkFlipHoldMs) {
      return true;
    }
    const int left = sliding ? kSlideRecheckMs : glass::kInkFlipHoldMs - static_cast<int>(held);
    dueMs = dueMs == 0 ? left : std::min(dueMs, left);
    return false;
  }

} // namespace adapt
