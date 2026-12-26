#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace texture_retry_budget {
  // A moved vector retains its allocation after downsampling shrinks its logical size.
  inline bool charge(std::size_t& used, const std::vector<std::uint8_t>& pixels, std::size_t limit) noexcept {
    const std::size_t bytes = pixels.capacity();
    if (used > limit || bytes > limit - used) {
      return false;
    }
    used += bytes;
    return true;
  }
}
