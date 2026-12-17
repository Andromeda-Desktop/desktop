#pragma once

#include "core/timer_manager.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

struct xdg_activation_token_v1;

namespace wayland {

  // Wayland replies and the timeout run on the same main loop. Retire the proxy
  // and timer before calling the client, which may re-enter or close the display.
  class ActivationRequests {
  public:
    using Token = xdg_activation_token_v1;
    using Done = std::function<void(std::string)>;
    using Destroy = void (*)(Token*);

    ActivationRequests() = default;
    ActivationRequests(const ActivationRequests&) = delete;
    ActivationRequests& operator=(const ActivationRequests&) = delete;

    void add(Token* token, Destroy destroy, Done done, std::chrono::milliseconds budget = std::chrono::seconds(1)) {
      const auto [it, inserted] = m_pending.try_emplace(token, token, destroy, std::move(done), Clock::now() + budget);
      if (!inserted) return;
      it->second.timer.start(budget, [this, token] { finish(token, {}); });
    }

    void finish(Token* token, std::string value) {
      const auto it = m_pending.find(token);
      if (it == m_pending.end()) return;
      if (Clock::now() >= it->second.deadline) value.clear();
      auto done = std::move(it->second.done);
      m_pending.erase(it);
      done(std::move(value));
    }

    // Disconnect cancels requests silently: the clients may already be tearing down.
    void clear() { m_pending.clear(); }

  private:
    using Clock = std::chrono::steady_clock;
    struct Pending {
      Pending(Token* proxy, Destroy destroy, Done callback, Clock::time_point end)
          : token(proxy, destroy), done(std::move(callback)), deadline(end) {}

      std::unique_ptr<Token, Destroy> token;
      Done done;
      Clock::time_point deadline;
      Timer timer;
    };
    std::unordered_map<Token*, Pending> m_pending;
  };

} // namespace wayland
