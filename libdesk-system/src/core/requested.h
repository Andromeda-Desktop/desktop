#pragma once

#include "core/latest_request.h"
#include "core/timer_manager.h"

#include <chrono>
#include <functional>
#include <optional>
#include <utility>
#include <variant>

// A value the user asked a backend for. A control shows value(): the newest wish while its request is open, else the
// real one. The service that owns the value holds this, so every view of it agrees. Main loop only.
template <typename T> class Requested {
public:
  using Ticket = LatestRequest::Ticket;
  // The longest the real value may trail the backend's answer.
  static constexpr std::chrono::milliseconds kTimeout{15000};

  // `onTimeout` runs when an answered request is given up: the owner tells its listeners there.
  explicit Requested(std::function<void()> onTimeout = {}, std::chrono::milliseconds timeout = kTimeout)
      : m_onTimeout(std::move(onTimeout)), m_timeout(timeout) {}

  // The timeout callback holds `this`.
  Requested(const Requested&) = delete;
  Requested& operator=(const Requested&) = delete;

  // A newer request replaces an open one; replies to the older one are ignored. No limit runs until the backend
  // answers (a password prompt may stand for minutes), so whoever sends the request must end or accept it.
  Ticket request(T wanted) {
    const Ticket ticket = m_latest.begin();
    m_state = Sent{std::move(wanted)};
    m_timer.stop();
    return ticket;
  }

  // The backend took the request and the real value may still be on its way: open until observe() sees it, at most
  // for the timeout.
  void accepted(Ticket ticket) {
    if (auto* sent = std::get_if<Sent>(&m_state); sent != nullptr && m_latest.current(ticket)) {
      Accepted next{std::move(sent->wanted)};
      m_state = std::move(next);
      m_timer.start(m_timeout, [this] {
        reset();
        if (const auto notify = m_onTimeout) {
          notify();
        }
      });
    }
  }

  // As above, for a backend that may have changed the value before it answered.
  void accepted(Ticket ticket, const T& actual) {
    accepted(ticket);
    if (current(ticket)) {
      observe(actual);
    }
  }

  // The backend refused, or the real value was read after its answer. True when this ended the open request.
  bool end(Ticket ticket) {
    if (!current(ticket)) {
      return false;
    }
    reset();
    return true;
  }

  // The real value changed. True when that completed the open request.
  bool observe(const T& actual) {
    const auto* taken = std::get_if<Accepted>(&m_state);
    if (taken == nullptr || !(taken->wanted == actual)) {
      return false;
    }
    reset();
    return true;
  }

  // Gives up the open request: the thing it was for is gone.
  void reset() {
    m_latest.cancel();
    m_state = Idle{};
    m_timer.stop();
  }

  [[nodiscard]] bool current(Ticket ticket) const { return open() && m_latest.current(ticket); }
  [[nodiscard]] bool open() const { return !std::holds_alternative<Idle>(m_state); }

  [[nodiscard]] std::optional<T> wanted() const {
    return std::visit(
        Match{
            [](const Idle&) { return std::optional<T>(); },
            [](const Sent& s) { return std::optional<T>(s.wanted); },
            [](const Accepted& a) { return std::optional<T>(a.wanted); },
        },
        m_state
    );
  }

  [[nodiscard]] T value(const T& actual) const { return wanted().value_or(actual); }

private:
  struct Idle {};
  struct Sent {
    T wanted;
  };
  struct Accepted {
    T wanted;
  };
  template <typename... F> struct Match : F... {
    using F::operator()...;
  };

  LatestRequest m_latest;
  std::variant<Idle, Sent, Accepted> m_state;
  std::function<void()> m_onTimeout;
  std::chrono::milliseconds m_timeout;
  Timer m_timer;
};
