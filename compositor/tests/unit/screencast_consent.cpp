#include "check.h"
#include "core/screencast_consent.h"

using namespace andromeda;

namespace {

  using C = ScreenCastConsent;
  using E = ScreenCastConsentEvent;

  C run(C from, std::initializer_list<E> events) {
    for (const E event : events) {
      from = nextScreenCastConsent(from, event);
    }
    return from;
  }

} // namespace

ANDROMEDA_TEST(aRequestAsksAndARepeatedRequestKeepsAsking) {
  CHECK(run(C::NoShare, {E::ShareStarted, E::Request}) == C::Asking);
  CHECK(run(C::NoShare, {E::ShareStarted, E::Request, E::Request, E::Request}) == C::Asking);
}

ANDROMEDA_TEST(onlyConfirmApprovesTheShare) {
  CHECK(run(C::NoShare, {E::ShareStarted, E::Request, E::Confirm}) == C::Confirmed);
  CHECK(run(C::NoShare, {E::ShareStarted, E::Confirm}) == C::Unconfirmed);
  CHECK(run(C::NoShare, {E::Confirm, E::ShareStarted}) == C::Unconfirmed);
}

ANDROMEDA_TEST(dismissAsksAgainNextTime) {
  CHECK(run(C::NoShare, {E::ShareStarted, E::Request, E::Dismiss}) == C::Unconfirmed);
  CHECK(run(C::NoShare, {E::ShareStarted, E::Request, E::Dismiss, E::Request}) == C::Asking);
  CHECK(run(C::Confirmed, {E::Dismiss}) == C::Confirmed);
}

ANDROMEDA_TEST(endingTheShareRevokesConsent) {
  CHECK(run(C::Confirmed, {E::ShareEnded}) == C::NoShare);
  CHECK(run(C::Confirmed, {E::ShareEnded, E::ShareStarted}) == C::Unconfirmed);
  CHECK(run(C::Asking, {E::ShareEnded}) == C::NoShare);
  CHECK(run(C::NoShare, {E::Request}) == C::NoShare);
}

int main() { return RUN_TESTS(); }
