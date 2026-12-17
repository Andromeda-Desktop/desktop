#pragma once

#include <algorithm>
#include <filesystem>
#include <utility>
#include <vector>

// The original drop window has closed. Keep the transport receipt observing the actual daemon result.
// Do not cancel a finished job or pretend a cancellation request settled anything.
template <typename Observe, typename Finished, typename Adopt, typename Cancel>
void handoffLateDrop(Observe observe, Finished finished, Adopt adopt, Cancel cancel) {
  observe();
  if (!finished() && !adopt()) cancel();
}


// FileOps counts skipped files as progress. Only an exact top-level move record shows ownership actually moved.
inline bool dropMoveProven(const std::vector<std::filesystem::path>& sources,
                           const std::vector<std::pair<std::filesystem::path, std::filesystem::path>>& moves) {
  return !sources.empty() && std::ranges::all_of(sources, [&](const auto& source) {
    return std::ranges::any_of(moves, [&](const auto& move) {
      return move.first == source && !move.second.empty() && move.second.lexically_normal() != source.lexically_normal();
    });
  });
}
