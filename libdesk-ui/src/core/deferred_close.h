#pragma once

#include "core/deferred_call.h"

#include <functional>
#include <memory>
#include <utility>

// Closing is deferred and a guard can refuse it. Keep a window drawable, but not a launch target, until all
// its queued close callbacks finish. A callback may queue another close or destroy the owner synchronously.
class DeferredClose {
public:
  [[nodiscard]] bool pending() const noexcept { return !m_pending.expired(); }

  void post(std::weak_ptr<const void> alive, std::function<void()> callback) {
    auto ticket = m_pending.lock();
    if (!ticket) {
      ticket = std::make_shared<Ticket>();
      m_pending = ticket;
    }
    DeferredCall::callLaterIfAlive(std::move(alive), [ticket = std::move(ticket), callback = std::move(callback)]() mutable {
      callback();
      ticket.reset(); // takePending() can still own the callback until the end of the batch
    });
  }

private:
  struct Ticket {};
  std::weak_ptr<Ticket> m_pending;
};
