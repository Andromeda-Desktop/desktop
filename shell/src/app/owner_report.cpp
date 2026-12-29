#include "app/owner_report.h"

#include "app/main_loop.h"
#include "core/deferred_call.h"
#include "core/timer_manager.h"
#include "platform/surface.h"
#include "util/bounded_cache.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace {

  struct Use {
    std::uint64_t wakes = 0;
    std::size_t timers = 0;
    std::uint64_t frames = 0;
    std::size_t surfaces = 0;
    std::size_t surfaceBytes = 0;
    std::size_t cacheBytes = 0;
  };

} // namespace

std::string ownerOfSource(std::string_view file) {
  if (file.empty()) {
    return "(no owner)";
  }
  if (const std::size_t root = file.rfind("/src/"); root != std::string_view::npos) {
    file.remove_prefix(root + 5);
  }
  if (file.starts_with("app/features/")) {
    return std::string(file.substr(0, file.rfind('.')));
  }
  return std::string(file.substr(0, file.rfind('/')));
}

std::string ownerReport() {
  std::map<std::string, Use> owners;
  for (const TimerUse& timer : TimerManager::instance().uses()) {
    Use& use = owners[ownerOfSource(timer.file)];
    use.wakes += timer.fired;
    use.timers += timer.active;
  }
  for (const DeferredCall::Use& call : DeferredCall::uses()) {
    owners[ownerOfSource(call.file)].wakes += call.calls;
  }
  // A poll source has no source file here; it is its own owner.
  for (const MainLoop::SourceUse& source : MainLoop::sourceUses()) {
    owners["source " + source.type].wakes += source.wakes;
  }
  for (const SurfaceUse& surface : Surface::uses()) {
    Use& use = owners[ownerOfSource(surface.file)];
    use.frames += surface.frames;
    use.surfaces += surface.drawable;
    use.surfaceBytes += surface.bytes;
  }
  for (const CacheUsage& cache : BoundedCacheList::usage()) {
    owners[ownerOfSource(cache.file)].cacheBytes += cache.bytes;
  }

  std::vector<std::pair<std::string, Use>> rows(owners.begin(), owners.end());
  std::ranges::stable_sort(rows, std::ranges::greater{}, [](const auto& row) {
    return std::tuple(row.second.wakes, row.second.frames, row.second.surfaceBytes + row.second.cacheBytes);
  });
  std::string out = "owner\twakes\ttimers\tframes\tsurfaces\tsurface-bytes\tcache-bytes\n";
  for (const auto& [owner, use] : rows) {
    out += std::format(
        "{}\t{}\t{}\t{}\t{}\t{}\t{}\n", owner, use.wakes, use.timers, use.frames, use.surfaces, use.surfaceBytes,
        use.cacheBytes
    );
  }
  return out;
}
