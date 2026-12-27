#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>
#include "dbus/name_owner_watch.h"

class SessionBus;

namespace sdbus {
  class IProxy;
} // namespace sdbus

// What the shell knows of the lock process: whether it serves the bus name, and the lock it holds or was asked for.
class LockClientState {
public:
  // Reading: the process serves the name and its first state read is pending. Gone: it served the name and left.
  enum class Presence : std::uint8_t { Unresolved, Absent, Reading, Present, Gone };
  // Active: the process shows its lock surfaces but has not locked. While Locked, the process may be away or restarting.
  enum class Phase : std::uint8_t { Unlocked, Requested, Active, Locked, LockedRequested };
  enum class Notice : std::uint8_t { None, Locked, Unlocked, Aborted };

  struct OwnerChanged {
    bool owned = false;
  };
  // The GetAll reply; `ok` is false on a D-Bus error.
  struct StateRead {
    bool ok = false;
    bool active = false;
    bool locked = false;
  };
  struct StateChanged {
    std::string state;
  };
  struct LockAsked {
    std::string reason;
  };
  struct LockRefused {};
  using Event = std::variant<OwnerChanged, StateRead, StateChanged, LockAsked, LockRefused>;

  struct Result {
    bool accepted = false;
    Notice notice = Notice::None;
    // The first owner query has answered: run the whenResolved callbacks.
    bool resolved = false;
    bool readState = false;
    // Send Lock with this reason when the process serves the name.
    std::optional<std::string> sendLock;
    // The process left the bus with a lock it had been asked for and had not locked, or a lock is asked while it is
    // away. The lock is sent again when it returns, but whatever waited on this request must not run then: it may be
    // minutes later.
    bool requestOrphaned = false;
  };

  [[nodiscard]] Presence presence() const noexcept { return m_presence; }
  [[nodiscard]] Phase phase() const noexcept { return m_phase; }
  [[nodiscard]] bool owned() const noexcept { return m_presence == Presence::Reading || m_presence == Presence::Present; }
  [[nodiscard]] bool seen() const noexcept { return owned() || m_presence == Presence::Gone; }
  [[nodiscard]] bool resolved() const noexcept {
    return m_presence != Presence::Unresolved && m_presence != Presence::Reading;
  }
  [[nodiscard]] bool active() const noexcept { return m_phase != Phase::Unlocked; }
  [[nodiscard]] bool locked() const noexcept { return m_phase == Phase::Locked || m_phase == Phase::LockedRequested; }
  [[nodiscard]] bool requested() const noexcept {
    return m_phase == Phase::Requested || m_phase == Phase::LockedRequested;
  }
  [[nodiscard]] const std::string& requestReason() const noexcept { return m_requestReason; }

  Result apply(Event event) {
    return std::visit([this](auto&& e) { return on(std::forward<decltype(e)>(e)); }, std::move(event));
  }

private:
  static bool passwordOnly(std::string_view reason) noexcept { return reason == "phone" || reason == "lockdown"; }

  Result on(OwnerChanged event) {
    const bool wasResolved = resolved();
    const bool wasOwned = owned();
    if (event.owned) {
      m_presence = m_presence == Presence::Unresolved || m_presence == Presence::Reading ? Presence::Reading
                                                                                         : Presence::Present;
    } else if (m_presence == Presence::Unresolved) {
      m_presence = Presence::Absent;
    } else if (seen()) {
      m_presence = Presence::Gone;
    }
    Result result = accept(Notice::None);
    result.resolved = !wasResolved && resolved();
    result.readState = event.owned;
    result.requestOrphaned = wasOwned && !event.owned && requested() && !locked();
    return result;
  }

  Result on(StateRead event) {
    if (!seen()) {
      return {};
    }
    const bool wasResolved = resolved();
    if (m_presence == Presence::Reading) {
      m_presence = Presence::Present;
    }
    Result result = accept(Notice::None);
    result.resolved = !wasResolved;
    // Only StateChanged reports an unlock: a restarted process reads unlocked until its relock lands.
    if (event.ok && event.locked) {
      result.notice = settle(Phase::Locked);
    } else if (event.ok && (m_phase == Phase::Unlocked || m_phase == Phase::Active)) {
      m_phase = event.active ? Phase::Active : Phase::Unlocked;
    }
    // A lock asked for while the process was away is sent now, also when its state could not be read. Each read
    // follows a new owner: a restarted process relocks plain, so a held phone lock is sent again (no face, no
    // fingerprint).
    if (requested() && !(event.ok && event.active)) {
      result.sendLock = m_requestReason;
    } else if (locked() && passwordOnly(m_requestReason)) {
      result.sendLock = m_requestReason;
    }
    return result;
  }

  Result on(StateChanged event) {
    if (event.state == "locked") {
      return accept(settle(Phase::Locked));
    }
    if (event.state == "unlocked" || !locked()) {
      return accept(settle(Phase::Unlocked));
    }
    // A failed relock leaves the compositor's blank in place: the session is still locked.
    m_phase = Phase::Locked;
    return accept(Notice::None);
  }

  Result on(LockAsked event) {
    // A queued or held phone lock or lock down keeps its reason until the unlock: no grace, face or fingerprint.
    if (!(requested() || locked()) || passwordOnly(event.reason)) {
      m_requestReason = event.reason;
    }
    m_phase = locked() ? Phase::LockedRequested : Phase::Requested;
    Result result = accept(Notice::None);
    result.sendLock = std::move(event.reason);
    result.requestOrphaned = (m_presence == Presence::Absent || m_presence == Presence::Gone) && !locked();
    return result;
  }

  Result on(LockRefused /*event*/) {
    if (locked()) {
      return {};
    }
    return accept(settle(Phase::Unlocked));
  }

  static Result accept(Notice notice) {
    Result result;
    result.accepted = true;
    result.notice = notice;
    return result;
  }

  // The process reported locked or unlocked/aborted; either ends a pending request.
  Notice settle(Phase to) {
    const Phase from = std::exchange(m_phase, to);
    if (to != Phase::Locked) {
      m_requestReason.clear();
    }
    const bool wasLocked = from == Phase::Locked || from == Phase::LockedRequested;
    if (to == Phase::Locked) {
      return wasLocked ? Notice::None : Notice::Locked;
    }
    if (wasLocked) {
      return Notice::Unlocked;
    }
    return from != Phase::Unlocked ? Notice::Aborted : Notice::None;
  }

  Presence m_presence = Presence::Unresolved;
  Phase m_phase = Phase::Unlocked;
  std::string m_requestReason;
};

// Client of the lock process (`noctalia lock`, org.andromeda.Lock1). Once the shell has seen the process in this
// session it delegates to it while it serves the name or held the lock when it left: the restarted process locks
// itself again from the compositor's relock event. A session without the process (other compositors, no unit) never
// delegates.
class LockClient {
public:
  explicit LockClient(SessionBus& bus);
  ~LockClient();

  LockClient(const LockClient&) = delete;
  LockClient& operator=(const LockClient&) = delete;

  [[nodiscard]] bool delegating() const noexcept { return m_state.seen(); }
  [[nodiscard]] bool owned() const noexcept { return m_state.owned(); }
  // Lock requested or held; stays true from lock() until the process reports unlocked or aborted.
  [[nodiscard]] bool active() const noexcept { return m_state.active(); }
  [[nodiscard]] bool locked() const noexcept { return m_state.locked(); }

  // Runs fn once the first name-owner query has answered (at once when it has).
  void whenResolved(std::function<void()> fn);

  void lock(const std::string& reason);
  void primeCapture();
  void clearCapture();
  void prepareOutputPowerOff(std::function<void(bool)> done);
  void cancelOutputPowerOff();
  void outputsWoke();
  void skipLockOnNextSleep(bool skip);
  // The process shows its plain lock screen, as it crashed before (lock_recovery.h). Known from its first state read
  // on.
  [[nodiscard]] bool plain() const noexcept { return m_state.owned() && m_plain; }
  // Starts it again with the user's own lock screen; does nothing while locked.
  void leavePlain();
  // Once per plain process, when the session is not locked: at its start or at the unlock.
  void setPlainCallback(std::function<void()> callback) { m_plainCallback = std::move(callback); }

  // "locked", "unlocked" or "aborted", also for the state found when the process appears; "left" when the process
  // left the bus before it locked for a request (Result::requestOrphaned).
  void setStateCallback(std::function<void(const std::string&)> callback) { m_stateCallback = std::move(callback); }
  void setFailedAttemptsCallback(std::function<void(const std::vector<std::int64_t>&)> callback) {
    m_failedAttemptsCallback = std::move(callback);
  }

private:
  void onOwner(bool owned);
  void readState();
  void apply(LockClientState::Event event);
  void sendLock(const std::string& reason);
  void call(const char* method);
  void tellPlain();

  NameOwnerWatch m_lockOwner;
  std::unique_ptr<sdbus::IProxy> m_lock;
  LockClientState m_state;
  bool m_plain = false;
  bool m_plainTold = false;
  std::function<void()> m_plainCallback;
  std::vector<std::function<void()>> m_whenResolved;
  std::function<void(const std::string&)> m_stateCallback;
  std::function<void(const std::vector<std::int64_t>&)> m_failedAttemptsCallback;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
