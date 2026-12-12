#pragma once

#include <cstdint>

namespace andromeda {

  // Consent for the target-changing screencast actions, held once per active share. Asking means the warning panel
  // shows and the server holds the one command it asks about; Confirmed lets later changes apply directly until the
  // share ends.
  enum class ScreenCastConsent : uint8_t { NoShare, Unconfirmed, Asking, Confirmed };

  enum class ScreenCastConsentEvent : uint8_t {
    ShareStarted,
    ShareEnded,
    Request, // a set or follow action asked for a new target
    Confirm, // the user confirmed the panel: Enter, or a press of a bound screencast action
    Dismiss, // the panel went away without a confirmation
  };

  // The one transition rule. A request never confirms: only Confirm leaves Asking for Confirmed, so repeating an
  // action over IPC or from an event action replaces the command the panel asks about instead of approving it.
  constexpr ScreenCastConsent nextScreenCastConsent(ScreenCastConsent from, ScreenCastConsentEvent event) {
    using C = ScreenCastConsent;
    switch (event) {
    case ScreenCastConsentEvent::ShareStarted:
      return from == C::NoShare ? C::Unconfirmed : from;
    case ScreenCastConsentEvent::ShareEnded:
      return C::NoShare;
    case ScreenCastConsentEvent::Request:
      return from == C::Unconfirmed ? C::Asking : from;
    case ScreenCastConsentEvent::Confirm:
      return from == C::Asking ? C::Confirmed : from;
    case ScreenCastConsentEvent::Dismiss:
      return from == C::Asking ? C::Unconfirmed : from;
    }
    return from;
  }

} // namespace andromeda
