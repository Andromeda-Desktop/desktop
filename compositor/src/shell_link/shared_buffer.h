#pragma once

#include "model/still_port.h"

#include <cstdint>

namespace andromeda {

  // A locked buffer of a 32-bit `format` in the empty file `fd`, which it takes; null on failure, also for a bad fd.
  [[nodiscard]] LockedBuffer allocateShared(int fd, int width, int height, uint32_t format);
  // Ends writing to a buffer of allocateShared() whose memfd allows seals.
  [[nodiscard]] bool sealShared(wlr_buffer* buffer);

} // namespace andromeda
