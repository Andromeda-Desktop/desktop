#pragma once

#include <algorithm>
#include <cstdint>

struct TransportProgress {
  double position;
  double duration;
  bool eof;

  struct Key {
    std::int64_t second;
    double duration;
    bool eof;

    bool operator==(const Key&) const = default;
  };

  // The last frame's timestamp lands short of the duration; a file whose data ends early keeps its real position.
  static constexpr double kEndSnap = 1.0;

  [[nodiscard]] constexpr double elapsed() const {
    return eof && duration > 0.0 && duration - position < kEndSnap ? duration : position;
  }
  [[nodiscard]] constexpr double fraction() const {
    return duration > 0.0 ? std::clamp(elapsed() / duration, 0.0, 1.0) : 0.0;
  }
  [[nodiscard]] constexpr Key key() const { return {static_cast<std::int64_t>(elapsed()), duration, eof}; }
};
