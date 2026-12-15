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

  [[nodiscard]] constexpr double elapsed() const { return eof && duration > 0.0 ? duration : position; }
  [[nodiscard]] constexpr double fraction() const {
    return duration > 0.0 ? std::clamp(elapsed() / duration, 0.0, 1.0) : 0.0;
  }
  [[nodiscard]] constexpr Key key() const { return {static_cast<std::int64_t>(elapsed()), duration, eof}; }
};
