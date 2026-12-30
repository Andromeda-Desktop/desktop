#pragma once

#include <cstdint>
#include <memory>

struct wlr_buffer;

namespace andromeda {

  struct WlrBufferUnlock {
    void operator()(wlr_buffer* buffer) const;
  };
  using LockedBuffer = std::unique_ptr<wlr_buffer, WlrBufferUnlock>;

  // A locked buffer of a 32-bit `format` in the empty file `fd`, which it takes; null on failure, also for a bad fd.
  [[nodiscard]] LockedBuffer allocateShared(int fd, int width, int height, uint32_t format);
  // Ends writing to a buffer of allocateShared() whose memfd allows seals.
  [[nodiscard]] bool sealShared(wlr_buffer* buffer);

} // namespace andromeda
