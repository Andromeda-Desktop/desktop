#pragma once

#include "dbus/network/enterprise_credentials.h"
#include "dbus/network/network_types.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace network_enterprise {

  // What the sign-in form offers after a failed enterprise join. The name, password and options stay; only the
  // method or the chosen file changes.
  struct RetryAdvice {
    enum class Action : std::uint8_t {
      TryTtls,
      TryPeap,
      UseCertificate,
      ChooseFileAgain,
      TrustServer,      // Pin the server certificate the failure carries.
      ChooseServerFile, // Pick the file that names the server.
      TryAgain,
      None,
    };

    Action action = Action::None;

    bool operator==(const RetryAdvice&) const = default;
  };

  // `tried` is empty when the failed attempt's method is unknown (a saved profile): a rejection then has no better
  // method to suggest. `hasServerChain`: the failure carries the server's certificate chain, so trusting it can be offered.
  [[nodiscard]] constexpr RetryAdvice nextMethod(
      std::optional<EapMethod> tried, JoinFailureKind kind, bool hasServerChain
  ) noexcept {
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
    case JoinFailureKind::UntrustedServer:
      return {hasServerChain ? Action::TrustServer : Action::ChooseServerFile};
    case JoinFailureKind::NoAnswer:
      return {Action::TryAgain};
    case JoinFailureKind::NotFound:
    case JoinFailureKind::NoAddress:
    case JoinFailureKind::Other:
      break;
    }
    return {};
  }

  // wpa_supplicant's server-certificate verdict says no trusted authority signs the server (OpenSSL's verify error
  // text, hyphenated in 3.x), the only refusal that trusting the server's own root can fix. An expired certificate or
  // a server-name mismatch is refused for another reason.
  [[nodiscard]] constexpr bool unknownIssuerVerdict(std::string_view verdict) noexcept {
    for (const std::string_view known :
         {"self-signed certificate", "self signed certificate", "self-signed certificate in certificate chain",
          "self signed certificate in certificate chain", "unable to get local issuer certificate",
          "unable to get issuer certificate", "unable to verify the first certificate"}) {
      if (verdict == known) {
        return true;
      }
    }
    return false;
  }

} // namespace network_enterprise
