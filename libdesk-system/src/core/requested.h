#pragma once

#include "core/timer_manager.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <variant>

// A value the user asked a backend for. A control shows value(): the newest wish while its request is open, else the
// real one. The service that owns the value holds this, so every view of it agrees. Main loop only.
template <typename T> class Requested {
public:
  using Ticket = std::uint64_t;
  static constexpr std::chrono::milliseconds kTimeout{15000};

  // `onTimeout` runs when a request is given up: the owner tells its listeners there.
  explicit Requested(std::function<void()> onTimeout = {}, std::chrono::milliseconds timeout = kTimeout)
      : m_onTimeout(std::move(onTimeout)), m_timeout(timeout) {}

  // A newer request replaces an open one; replies to the older one are ignored.
  Ticket request(T wanted) {
    const Ticket ticket = nextTicket();
    m_state = Sent{std::move(wanted), ticket};
    m_timer.start(m_timeout, [this] {
      m_state = Idle{};
      if (const auto notify = m_onTimeout) {
        notify();
      }
    });
    return ticket;
  }

  // The backend took the request and the real value may still be on its way: open until observe() sees it.
  void accepted(Ticket ticket, const T& actual) {
    if (const auto* sent = std::get_if<Sent>(&m_state); sent != nullptr && sent->ticket == ticket) {
      Accepted next{sent->wanted, ticket};
      m_state = std::move(next);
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

  void reset() {
    m_state = Idle{};
    m_timer.stop();
  }

  [[nodiscard]] bool current(Ticket ticket) const {
    return std::visit(
        Match{
            [](const Idle&) { return false; },
            [ticket](const Sent& s) { return s.ticket == ticket; },
            [ticket](const Accepted& a) { return a.ticket == ticket; },
        },
        m_state
    );
  }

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
    Ticket ticket;
  };
  struct Accepted {
    T wanted;
    Ticket ticket;
  };
  template <typename... F> struct Match : F... {
    using F::operator()...;
  };

  // One sequence for all instances, so a reply never matches a request made by a later instance.
  static Ticket nextTicket() {
    static Ticket last = 0;
    return ++last;
  }

  std::variant<Idle, Sent, Accepted> m_state;
  std::function<void()> m_onTimeout;
  std::chrono::milliseconds m_timeout;
  Timer m_timer;
};
