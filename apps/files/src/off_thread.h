#pragma once

#include "core/blocking_pool.h"
#include "core/deferred_call.h"

#include <memory>
#include <utility>

// Runs `work` off the UI thread and hands its result to `done` on it, unless the window is gone by then.
template <typename Work, typename Done> void offThread(const std::shared_ptr<bool>& window, Work work, Done done) {
  BlockingPool::instance().run([alive = std::weak_ptr<bool>(window), work = std::move(work), done = std::move(done)]() mutable {
    auto result = std::make_shared<decltype(work())>(work());
    DeferredCall::callLater([alive = std::move(alive), done = std::move(done), result = std::move(result)]() mutable {
      if (!alive.expired()) {
        done(*result);
      }
    });
  });
}
