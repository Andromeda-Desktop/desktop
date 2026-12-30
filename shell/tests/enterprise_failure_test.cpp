#include "shell/network/enterprise_failure.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <optional>
#include <string_view>
#include <vector>

namespace {

  using network_enterprise::EapMethod;
  using network_sign_in::Action;
  using network_sign_in::actionLabelKey;
  using network_sign_in::describeFailure;

  JoinFailure failed(std::optional<EapMethod> method, JoinFailureKind kind) {
    return JoinFailure{"campus", method, kind, std::nullopt};
  }

} // namespace

TEST_MAIN(enterprise_failure) {
  // A refused password names the method that was tried and leads to the next one.
  {
    const auto note = describeFailure(failed(EapMethod::Peap, JoinFailureKind::Rejected), true);
    TEST_CHECK(note.titleKey == "control-center.sign-in.failure.rejected-peap-title");
    TEST_CHECK(note.bodyKey == "control-center.sign-in.failure.rejected-peap-body");
    TEST_CHECK((note.actions == std::vector<Action>{Action::TryTtls, Action::UseCertificate}));
  }
  {
    const auto note = describeFailure(failed(EapMethod::Peap, JoinFailureKind::Rejected), false);
    TEST_CHECK((note.actions == std::vector<Action>{Action::TryTtls}));
  }
  {
    const auto note = describeFailure(failed(EapMethod::Ttls, JoinFailureKind::Rejected), true);
    TEST_CHECK(note.titleKey == "control-center.sign-in.failure.rejected-ttls-title");
    TEST_CHECK((note.actions == std::vector<Action>{Action::UseCertificate}));
  }
  // Without a usable certificate path the sheet cannot offer one, so a refused TTLS ends with no button.
  TEST_CHECK(describeFailure(failed(EapMethod::Ttls, JoinFailureKind::Rejected), false).actions.empty());
  {
    const auto note = describeFailure(failed(EapMethod::Tls, JoinFailureKind::Rejected), true);
    TEST_CHECK(note.titleKey == "control-center.sign-in.failure.rejected-certificate-title");
    TEST_CHECK((note.actions == std::vector<Action>{Action::ChooseFileAgain}));
  }
  {
    // A saved profile's method is unknown, so the only retry is the same attempt.
    const auto note = describeFailure(failed(std::nullopt, JoinFailureKind::Rejected), true);
    TEST_CHECK(note.titleKey == "control-center.sign-in.failure.rejected-title");
    TEST_CHECK((note.actions == std::vector<Action>{Action::TryAgain}));
  }
  {
    const auto note = describeFailure(failed(EapMethod::Tls, JoinFailureKind::BadCertificate), true);
    TEST_CHECK(note.titleKey == "control-center.sign-in.failure.bad-certificate-title");
    TEST_CHECK(note.bodyKey == "control-center.sign-in.failure.bad-certificate-body");
    TEST_CHECK((note.actions == std::vector<Action>{Action::ChooseFileAgain}));
  }
  {
    const auto note = describeFailure(failed(EapMethod::Peap, JoinFailureKind::NoAnswer), true);
    TEST_CHECK(note.titleKey == "control-center.sign-in.failure.no-answer-title");
    TEST_CHECK((note.actions == std::vector<Action>{Action::TryAgain}));
  }
  // A server no authority vouches for: with its chain the sheet offers to trust it, else only the file.
  {
    JoinFailure withChain = failed(EapMethod::Peap, JoinFailureKind::UntrustedServer);
    withChain.server = ServerChain{{1, 2}, {3, 4}, "ab"};
    const auto note = describeFailure(withChain, true);
    TEST_CHECK(note.titleKey == "control-center.sign-in.failure.untrusted-server-title");
    TEST_CHECK(note.bodyKey == "control-center.sign-in.failure.untrusted-server-body");
    TEST_CHECK((note.actions == std::vector<Action>{Action::TrustServer, Action::ChooseServerFile}));
    TEST_CHECK(describeFailure(withChain, false).actions.size() == 2);
  }
  {
    const auto note = describeFailure(failed(EapMethod::Peap, JoinFailureKind::UntrustedServer), true);
    TEST_CHECK(note.titleKey == "control-center.sign-in.failure.untrusted-server-file-title");
    TEST_CHECK(note.bodyKey == "control-center.sign-in.failure.untrusted-server-file-body");
    TEST_CHECK((note.actions == std::vector<Action>{Action::ChooseServerFile}));
  }
  // Failures a new sign-in cannot fix offer no button.
  for (const auto kind : {JoinFailureKind::NotFound, JoinFailureKind::NoAddress, JoinFailureKind::Other}) {
    TEST_CHECK(describeFailure(failed(EapMethod::Peap, kind), true).actions.empty());
  }
  TEST_CHECK(describeFailure(failed(std::nullopt, JoinFailureKind::NotFound), true).titleKey
             == "control-center.sign-in.failure.not-found-title");
  TEST_CHECK(describeFailure(failed(std::nullopt, JoinFailureKind::NoAddress), true).bodyKey
             == "control-center.sign-in.failure.no-address-body");
  TEST_CHECK(describeFailure(failed(std::nullopt, JoinFailureKind::Other), true).titleKey
             == "control-center.sign-in.failure.other-title");

  TEST_CHECK(actionLabelKey(Action::TryTtls) == "control-center.sign-in.failure.try-ttls");
  TEST_CHECK(actionLabelKey(Action::TryPeap) == "control-center.sign-in.failure.try-peap");
  TEST_CHECK(actionLabelKey(Action::UseCertificate) == "control-center.sign-in.failure.use-certificate");
  TEST_CHECK(actionLabelKey(Action::ChooseFileAgain) == "control-center.sign-in.failure.choose-file-again");
  TEST_CHECK(actionLabelKey(Action::TryAgain) == "control-center.sign-in.failure.try-again");
  TEST_CHECK(actionLabelKey(Action::TrustServer) == "control-center.sign-in.failure.trust-server");
  TEST_CHECK(actionLabelKey(Action::ChooseServerFile) == "control-center.sign-in.failure.choose-server-file");
  TEST_CHECK(actionLabelKey(Action::None).empty());

  return 0;
}
