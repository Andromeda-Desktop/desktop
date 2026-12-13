#pragma once

#include "core/latest_request.h"

#include <string>
#include <utility>

// A write has two phases: System1 must accept Set, then a fresh GetAll
// must confirm Profile. A read already in flight cannot answer a later Set.
class ProfileRequest {
public:
  using Ticket = LatestRequest::Ticket;

  [[nodiscard]] Ticket begin(std::string name) {
    m_pending = std::move(name);
    m_failed.clear();
    m_epoch.advance();
    m_waitingForSet = true;
    return m_epoch.ticket();
  }

  [[nodiscard]] Ticket readTicket() const { return m_epoch.ticket(); }
  [[nodiscard]] bool current(Ticket ticket) const { return m_epoch.current(ticket); }
  [[nodiscard]] const std::string& confirmed() const { return m_confirmed; }
  [[nodiscard]] const std::string& pending() const { return m_pending; }
  [[nodiscard]] const std::string& failed() const { return m_failed; }

  void accepted() {
    m_waitingForSet = false;
    m_epoch.advance();
  }

  void fail() {
    m_failed = std::exchange(m_pending, {});
    m_waitingForSet = false;
    m_epoch.advance();
  }

  // Returns true if the UI needs a refresh even though the optimistic
  // profile and the service's profile now agree.
  bool read(Ticket ticket, const std::string& actual) {
    if (!current(ticket) || m_waitingForSet) {
      return false;
    }
    const bool changed = actual != m_confirmed || !m_pending.empty();
    m_confirmed = actual;
    if (!m_pending.empty() && actual != m_pending) {
      fail();
    } else {
      m_pending.clear();
      if (actual == m_failed) {
        m_failed.clear();
      }
    }
    return changed;
  }

  [[nodiscard]] bool needsRead(Ticket ticket) const {
    return current(ticket) && !m_waitingForSet && !m_pending.empty();
  }

private:
  RequestEpoch m_epoch;
  bool m_waitingForSet = false;
  std::string m_pending;
  std::string m_failed;
  std::string m_confirmed;
};
