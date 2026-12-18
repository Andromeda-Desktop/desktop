#pragma once

#include "dbus/network/enterprise_retry_advice.h"
#include "dbus/network/network_types.h"

#include <string_view>
#include <vector>

namespace network_sign_in {

  using Action = network_enterprise::RetryAdvice::Action;

  // What the sign-in sheet says about a failed join: translation keys for the card and the buttons it offers.
  struct FailureNote {
    std::string_view titleKey;
    std::string_view bodyKey;
    std::vector<Action> actions; // the first is the main button
  };

  // `certificateAllowed`: the network accepts EAP-TLS, so a rejected password can still lead to a certificate.
  [[nodiscard]] FailureNote describeFailure(const JoinFailure& failure, bool certificateAllowed);

  [[nodiscard]] std::string_view actionLabelKey(Action action) noexcept;

} // namespace network_sign_in
