#include "shell/network/enterprise_failure.h"

namespace network_sign_in {

  namespace {

    using network_enterprise::EapMethod;

    struct Keys {
      std::string_view title;
      std::string_view body;
    };

    Keys rejectedKeys(const std::optional<EapMethod>& method) {
      if (!method.has_value()) {
        return {"control-center.sign-in.failure.rejected-title", "control-center.sign-in.failure.rejected-body"};
      }
      switch (*method) {
      case EapMethod::Peap:
        return {"control-center.sign-in.failure.rejected-peap-title",
                "control-center.sign-in.failure.rejected-peap-body"};
      case EapMethod::Ttls:
        return {"control-center.sign-in.failure.rejected-ttls-title",
                "control-center.sign-in.failure.rejected-ttls-body"};
      case EapMethod::Tls:
        break;
      }
      return {"control-center.sign-in.failure.rejected-certificate-title",
              "control-center.sign-in.failure.rejected-certificate-body"};
    }

    Keys keysFor(const JoinFailure& failure) {
      switch (failure.kind) {
      case JoinFailureKind::Rejected:
        return rejectedKeys(failure.method);
      case JoinFailureKind::BadCertificate:
        return {"control-center.sign-in.failure.bad-certificate-title",
                "control-center.sign-in.failure.bad-certificate-body"};
      case JoinFailureKind::UntrustedServer:
        if (failure.server.has_value()) {
          return {"control-center.sign-in.failure.untrusted-server-title",
                  "control-center.sign-in.failure.untrusted-server-body"};
        }
        return {"control-center.sign-in.failure.untrusted-server-file-title",
                "control-center.sign-in.failure.untrusted-server-file-body"};
      case JoinFailureKind::NoAnswer:
        return {"control-center.sign-in.failure.no-answer-title", "control-center.sign-in.failure.no-answer-body"};
      case JoinFailureKind::NotFound:
        return {"control-center.sign-in.failure.not-found-title", "control-center.sign-in.failure.not-found-body"};
      case JoinFailureKind::NoAddress:
        return {"control-center.sign-in.failure.no-address-title", "control-center.sign-in.failure.no-address-body"};
      case JoinFailureKind::Other:
        break;
      }
      return {"control-center.sign-in.failure.other-title", "control-center.sign-in.failure.other-body"};
    }

  } // namespace

  FailureNote describeFailure(const JoinFailure& failure, bool certificateAllowed) {
    const Keys keys = keysFor(failure);
    FailureNote note{.titleKey = keys.title, .bodyKey = keys.body, .actions = {}};
    const Action main = network_enterprise::nextMethod(failure.method, failure.kind, failure.server.has_value()).action;
    if (main == Action::None || (main == Action::UseCertificate && !certificateAllowed)) {
      return note;
    }
    note.actions.push_back(main);
    if (main == Action::TrustServer) {
      note.actions.push_back(Action::ChooseServerFile);
    }
    if (main == Action::TryTtls && certificateAllowed) {
      note.actions.push_back(Action::UseCertificate);
    }
    return note;
  }

  std::string_view actionLabelKey(Action action) noexcept {
    switch (action) {
    case Action::TryTtls:
      return "control-center.sign-in.failure.try-ttls";
    case Action::TryPeap:
      return "control-center.sign-in.failure.try-peap";
    case Action::UseCertificate:
      return "control-center.sign-in.failure.use-certificate";
    case Action::ChooseFileAgain:
      return "control-center.sign-in.failure.choose-file-again";
    case Action::TrustServer:
      return "control-center.sign-in.failure.trust-server";
    case Action::ChooseServerFile:
      return "control-center.sign-in.failure.choose-server-file";
    case Action::TryAgain:
      return "control-center.sign-in.failure.try-again";
    case Action::None:
      break;
    }
    return {};
  }

} // namespace network_sign_in
