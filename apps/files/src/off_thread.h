#pragma once

#include "core/blocking_pool.h"
#include "core/deferred_call.h"

#include <filesystem>
#include <memory>
#include <utility>

// Runs `work` off the UI thread and hands its result to `done` on it, unless the window is gone by then. `path` is what
// the work reads or writes (BlockingPool's per-mount limit); empty for work on no user-chosen file.
template <typename Work, typename Done>
void offThread(const std::shared_ptr<bool>& window, const std::filesystem::path& path, Work work, Done done) {
  BlockingPool::instance().run(path, [alive = std::weak_ptr<bool>(window), work = std::move(work),
                                      done = std::move(done)]() mutable {
    auto result = std::make_shared<decltype(work())>(work());
    DeferredCall::callLater([alive = std::move(alive), done = std::move(done), result = std::move(result)]() mutable {
      if (!alive.expired()) {
        done(*result);
      }
    });
  });
}
