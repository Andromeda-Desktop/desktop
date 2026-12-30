#pragma once

#include "core/activation_context.h"
#include "core/session_activity.h"
#include "protocols/latest_request.h"

namespace andromeda {

  // Whether the session is locked, asleep or ending. Server writes it; everything else reads it. It outlives every
  // window and output, which ask stopping() while they die.
  class SessionState {
  public:
    SessionState() = default;
    SessionState(const SessionState&) = delete;
    SessionState& operator=(const SessionState&) = delete;

    [[nodiscard]] SessionActivity activity() const { return m_activity; }
    // A locked session outlives its lock client, so this is not a question for the LockPort.
    [[nodiscard]] bool locked() const { return andromeda::locked(m_activity); }
    // Whether the session's phase takes a lock client's unlock: a restart lock or a suspend refuses it.
    [[nodiscard]] bool unlockAllowed() const { return nextActivity(m_activity, SessionEvent::Unlock).has_value(); }
    [[nodiscard]] ActivationContext activationContext() const { return {m_activationEpoch.ticket().id, !locked()}; }
    [[nodiscard]] LatestRequest::Ticket activityTicket() const { return m_activityEpoch.ticket(); }
    // The compositor is on its way out: nothing new may be scheduled.
    [[nodiscard]] bool stopping() const { return m_stopping; }

    // The activity changes only by nextActivity(); an event it rejects changes nothing.
    void apply(SessionEvent event) { m_activity = nextActivity(m_activity, event).value_or(m_activity); }
    // Every activityTicket() handed out so far is stale from here on.
    void endActivityTickets() { m_activityEpoch.advance(); }
    // Focus authority granted so far never becomes current again.
    void endActivations() { m_activationEpoch.advance(); }
    void setStopping() { m_stopping = true; }

  private:
    SessionActivity m_activity = SessionActivity::Active;
    RequestEpoch m_activationEpoch;
    RequestEpoch m_activityEpoch;
    bool m_stopping = false;
  };

} // namespace andromeda
