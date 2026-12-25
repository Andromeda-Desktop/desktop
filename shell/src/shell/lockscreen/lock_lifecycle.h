#pragma once

#include <cstdint>
#include <optional>
#include <utility>

// The in-process ext_session_lock_v1 lifecycle. The compositor answers every lock request with exactly one of
// `locked` or `finished`; before that answer neither destroy nor unlock_and_destroy is legal (wlroots posts a
// protocol error for both), so an unlock that lands while Pending waits in Cancelling for the answer.
class LockLifecycle {
public:
  enum class Phase : std::uint8_t {
    Idle,
    Deferred,   // lock wanted, no usable output yet
    Starting,   // inside lock(), before the lock object exists
    Pending,    // lock object sent, compositor has not answered
    Cancelling, // unlock wanted while Pending: tear down on the answer
    Locked,
    Unlocking,  // exit transition running
  };
  enum class Event : std::uint8_t {
    Defer,
    Start,
    Requested,
    Locked,   // compositor `locked`
    Finished, // compositor `finished`
    Unlock,
    UnlockDone, // exit transition complete (or none)
    Fail,       // lock() could not finish setting up
    Abandon,    // the owner dies: drop the proxy only, so the compositor keeps the session locked
  };
  // Request to send on the lock object; None frees only the client proxy. Teardown to Idle follows it.
  enum class Wire : std::uint8_t { None, Destroy, UnlockAndDestroy };
  // Why a lock runs, ordered by strength: Switch (somebody else gets the screen) and Sleep offer no grace, Phone also
  // asks for the password only.
  enum class Relock : std::uint8_t { None, Plain, Switch, Sleep, Phone };

  // The passwordless grace of the lock that runs or waits. It opens once per lock request, a revoke (sleep,
  // resume, an unlock attempt) closes it for the rest of that lock, and only the lock's end clears it.
  enum class Grace : std::uint8_t { None, Open, Revoked };

  // What one lock request carries through a deferral: a lock that waited for an output resumes with its reason,
  // its relock mode (the compositor already holds a secure blank) and its grace, instead of starting over.
  struct Request {
    Relock reason = Relock::None;
    bool relock = false;
    Grace grace = Grace::None;
    std::int64_t graceFrom = 0; // CLOCK_BOOTTIME millis the grace opened at
  };

  struct Step {
    bool accepted = false;
    Wire wire = Wire::None;
  };

  [[nodiscard]] Phase phase() const noexcept { return m_phase; }
  [[nodiscard]] Relock queuedRelock() const noexcept { return m_queued.reason; }
  // The reason of the lock that runs or waits for an output; None while Idle.
  [[nodiscard]] Relock reason() const noexcept { return m_reason; }

  // Start or Defer with a reason; a lock that already runs or waits keeps the stronger one.
  Step on(Event event, Relock reason) noexcept {
    const Step step = on(event);
    if (step.accepted) {
      require(reason);
    }
    return step;
  }
  // Start or Defer with a request. A relock starts with its grace revoked: the compositor already held the session
  // locked, so no passwordless window follows it. Any other request opens its grace now.
  Step begin(Event event, const Request& request, std::int64_t nowMillis) noexcept {
    const Step step = on(event, request.reason);
    resume(request);
    if (!request.relock) {
      openGrace(nowMillis);
    }
    return step;
  }
  [[nodiscard]] Request request() const noexcept {
    return {.reason = m_reason, .relock = m_relockMode, .grace = m_grace, .graceFrom = m_graceFrom};
  }
  // Carries an earlier request's facts into the lock that now starts or waits; Idle ignores it. The reason only
  // strengthens, a relock stays a relock, and a revoked grace stays revoked.
  void resume(const Request& request) noexcept {
    if (m_phase == Phase::Idle) {
      return;
    }
    require(request.reason);
    m_relockMode = m_relockMode || request.relock;
    if (request.grace == Grace::Revoked || request.relock) {
      m_grace = Grace::Revoked;
    } else if (request.grace == Grace::Open && m_grace == Grace::None) {
      m_grace = Grace::Open;
      m_graceFrom = request.graceFrom;
    }
  }
  [[nodiscard]] bool relockMode() const noexcept { return m_relockMode; }
  // Opens the grace of a lock that has none yet; a lock whose grace is open or revoked keeps it.
  void openGrace(std::int64_t nowMillis) noexcept {
    if (m_phase != Phase::Idle && m_grace == Grace::None) {
      m_grace = Grace::Open;
      m_graceFrom = nowMillis;
    }
  }
  void revokeGrace() noexcept {
    if (m_grace == Grace::Open) {
      m_grace = Grace::Revoked;
    }
  }
  // When the grace opened, while it is open.
  [[nodiscard]] std::optional<std::int64_t> graceOpenedAt() const noexcept {
    return m_grace == Grace::Open ? std::optional{m_graceFrom} : std::nullopt;
  }

  // A running lock takes a stronger reason (a phone lock on top of a plain one); Idle ignores it.
  void require(Relock reason) noexcept {
    if (m_phase != Phase::Idle && reason > m_reason) {
      m_reason = reason;
    }
  }
  // The lock object exists and the compositor may hold the session locked.
  [[nodiscard]] bool active() const noexcept {
    return m_phase == Phase::Pending || m_phase == Phase::Cancelling || m_phase == Phase::Locked
        || m_phase == Phase::Unlocking;
  }
  // The compositor has confirmed the lock (locked event received).
  [[nodiscard]] bool locked() const noexcept { return m_phase == Phase::Locked || m_phase == Phase::Unlocking; }
  // The session is locked or a lock is on its way, including a relock queued behind a teardown. When false, a
  // lock request starts a lock (Idle, Deferred) or queues one (Unlocking, Cancelling).
  [[nodiscard]] bool lockAhead() const noexcept {
    return m_phase == Phase::Starting || m_phase == Phase::Pending || m_phase == Phase::Locked
        || m_queued.reason != Relock::None;
  }

  // The exit transition or a cancelled request runs: the session goes unlocked unless a relock follows.
  [[nodiscard]] bool tearingDown() const noexcept { return m_phase == Phase::Unlocking || m_phase == Phase::Cancelling; }

  // The relock stays queued through the move to Idle until the owner takes it, after its teardown hooks ran.
  Request takeQueued() noexcept { return std::exchange(m_queued, Request{}); }

  // Queues a lock for after the current teardown: the strongest reason wins and one relock request makes the queued
  // lock a relock. The grace opens when the queued lock starts. False when no teardown is running.
  bool queueRelock(const Request& request) noexcept {
    if (!tearingDown()) {
      return false;
    }
    if (request.reason > m_queued.reason) {
      m_queued.reason = request.reason;
    }
    m_queued.relock = m_queued.relock || request.relock;
    return true;
  }

  Step on(Event event) noexcept {
    using enum Phase;
    if (event == Event::Abandon) {
      m_queued = Request{};
      return idle(Wire::None);
    }
    switch (m_phase) {
    case Idle:
      if (event == Event::Defer) {
        return go(Deferred);
      }
      if (event == Event::Start) {
        return go(Starting);
      }
      break;
    case Deferred:
      if (event == Event::Defer) {
        return go(Deferred);
      }
      if (event == Event::Start) {
        return go(Starting);
      }
      if (event == Event::Unlock || event == Event::Fail) {
        return idle(Wire::None);
      }
      break;
    case Starting:
      if (event == Event::Defer) {
        return go(Deferred);
      }
      if (event == Event::Requested) {
        return go(Pending);
      }
      if (event == Event::Fail) {
        return idle(Wire::None);
      }
      break;
    case Pending:
      if (event == Event::Locked) {
        return go(Locked);
      }
      if (event == Event::Finished) {
        return idle(Wire::Destroy);
      }
      if (event == Event::Unlock || event == Event::Fail) {
        return go(Cancelling);
      }
      break;
    case Cancelling:
      if (event == Event::Locked) {
        return idle(Wire::UnlockAndDestroy);
      }
      if (event == Event::Finished) {
        return idle(Wire::Destroy);
      }
      break;
    case Locked:
      if (event == Event::Unlock) {
        return go(Unlocking);
      }
      if (event == Event::Finished) {
        return idle(Wire::UnlockAndDestroy);
      }
      break;
    case Unlocking:
      if (event == Event::UnlockDone || event == Event::Finished) {
        return idle(Wire::UnlockAndDestroy);
      }
      break;
    }
    return {};
  }

private:
  Step go(Phase next) noexcept {
    m_phase = next;
    return {.accepted = true};
  }
  Step idle(Wire wire) noexcept {
    m_phase = Phase::Idle;
    m_reason = Relock::None;
    m_relockMode = false;
    m_grace = Grace::None;
    m_graceFrom = 0;
    return {.accepted = true, .wire = wire};
  }

  Phase m_phase = Phase::Idle;
  Request m_queued;
  Relock m_reason = Relock::None;
  bool m_relockMode = false;
  Grace m_grace = Grace::None;
  std::int64_t m_graceFrom = 0;
};
