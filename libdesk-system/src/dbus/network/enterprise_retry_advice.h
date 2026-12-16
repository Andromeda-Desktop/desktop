#pragma once

#include "dbus/network/enterprise_credentials.h"
#include "dbus/network/network_types.h"

#include <cstdint>
#include <optional>

namespace network_enterprise {

  // What the sign-in form offers after a failed enterprise join. The name, password and options stay; only the
  // method or the chosen file changes.
  struct RetryAdvice {
    enum class Action : std::uint8_t {
      TryTtls,
      TryPeap,
      UseCertificate,
      ChooseFileAgain,
      TryAgain,
      None,
    };

    Action action = Action::None;

    bool operator==(const RetryAdvice&) const = default;
  };

  // `tried` is empty when the failed attempt's method is unknown (a saved profile): a rejection then has no better
  // method to suggest.
  [[nodiscard]] constexpr RetryAdvice nextMethod(std::optional<EapMethod> tried, JoinFailureKind kind) noexcept {
    using Action = RetryAdvice::Action;
    switch (kind) {
    case JoinFailureKind::Rejected:
      if (!tried.has_value()) {
        return {Action::TryAgain};
      }
      switch (*tried) {
      case EapMethod::Peap:
        return {Action::TryTtls};
      case EapMethod::Ttls:
        return {Action::UseCertificate};
      case EapMethod::Tls:
        return {Action::ChooseFileAgain};
      }
      return {};
    case JoinFailureKind::BadCertificate:
      return {Action::ChooseFileAgain};
    case JoinFailureKind::NoAnswer:
      return {Action::TryAgain};
    case JoinFailureKind::NotFound:
    case JoinFailureKind::NoAddress:
    case JoinFailureKind::Other:
      break;
    }
    return {};
  }

} // namespace network_enterprise
