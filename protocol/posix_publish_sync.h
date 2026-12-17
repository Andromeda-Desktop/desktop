#pragma once

#include "async_file_writer.h"
#include <unistd.h>

namespace andromeda {
  // Call only from the worker that owns a multi-file durable publication. Report a blocking main-loop
  // write through the same accounting used by the standard atomic writer if a caller violates that boundary.
  inline bool syncPublicationFd(int fd, const std::filesystem::path& ownerPath) {
    noteBlockingWrite(ownerPath);
    return ::fsync(fd) == 0;
  }
}
