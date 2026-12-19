#pragma once

#include <optional>

namespace adapt {
  template <typename T> struct Stream {
    std::optional<T> sent;
  };

  template <typename T, typename Near>
  [[nodiscard]] bool due(const Stream<T>& stream, const T& next, Near near, bool sliding, int& dueMs) {
    if (!stream.sent) {
      return true;
    }
    if (near(*stream.sent, next)) {
      return false;
    }
    if (sliding) {
      dueMs = 16;
      return false;
    }
    return true;
  }

} // namespace adapt
