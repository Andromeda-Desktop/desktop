#pragma once

#include <cstdint>
#include <optional>
#include <sys/types.h>

namespace term {

// The memory every process of a terminal session uses together, in bytes: the shell and all it runs that stayed in
// its session (jobs, background jobs, their children). Linux sums PSS, so pages the processes share count once;
// macOS sums the physical footprint, as Activity Monitor. nullopt: no process of the session is readable.
// Reads /proc (or libproc) for every process: run it off the UI thread.
[[nodiscard]] std::optional<std::uint64_t> sessionMemory(pid_t session);

} // namespace term
