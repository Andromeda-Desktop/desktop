#include "dbus/network/enterprise_credentials.h"
#include "dbus/network/enterprise_retry_advice.h"
#include "dbus/network/network_types.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <optional>
#include <string>
#include <string_view>

namespace {

  using network_enterprise::EapMethod;
  using network_enterprise::EnterpriseCredentials;
  using network_enterprise::Phase2Auth;
  using network_enterprise::Validation;

  // A credential set that passes validation, used as the base for negative cases.
  EnterpriseCredentials validCredentials() {
    EnterpriseCredentials credentials;
    credentials.eap = EapMethod::Peap;
    credentials.phase2 = Phase2Auth::MsChapV2;
    credentials.identity = "user@example.edu";
    credentials.password = security::SecureBuffer(std::string_view("secret"));
    credentials.domainSuffixMatch = "example.edu";
    return credentials;
  }

  std::string toString(const std::vector<std::uint8_t>& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  }

  // A certificate sign-in that passes validation: a PKCS#12 bundle, no password.
  EnterpriseCredentials validTlsCredentials() {
    EnterpriseCredentials credentials;
    credentials.eap = EapMethod::Tls;
    credentials.identity = "user@example.edu";
    credentials.clientCertPath = "/home/user/.local/share/andromeda/wifi-certs/0a1b.p12";
    return credentials;
  }

} // namespace

TEST_MAIN(enterprise_credentials) {
  TEST_CHECK(network_enterprise::eapName(EapMethod::Peap) == "peap");
  TEST_CHECK(network_enterprise::eapName(EapMethod::Ttls) == "ttls");
  TEST_CHECK(network_enterprise::phase2Name(Phase2Auth::MsChapV2) == "mschapv2");
  TEST_CHECK(network_enterprise::phase2Name(Phase2Auth::Pap) == "pap");
  TEST_CHECK(network_enterprise::phase2Name(Phase2Auth::MsChap) == "mschap");
  TEST_CHECK(network_enterprise::phase2Name(Phase2Auth::Chap) == "chap");

  // PEAP tunnels MSCHAPv2 only; TTLS takes the password-based set.
  TEST_CHECK(network_enterprise::phase2Supported(EapMethod::Peap, Phase2Auth::MsChapV2));
  TEST_CHECK(!network_enterprise::phase2Supported(EapMethod::Peap, Phase2Auth::Pap));
  TEST_CHECK(!network_enterprise::phase2Supported(EapMethod::Peap, Phase2Auth::Chap));
  TEST_CHECK(network_enterprise::phase2Supported(EapMethod::Ttls, Phase2Auth::Pap));
  TEST_CHECK(network_enterprise::phase2Supported(EapMethod::Ttls, Phase2Auth::MsChapV2));

  // Only plain wpa-eap is satisfiable with a password. Offering the form for a
  // Suite-B AP would build a profile NM bounces for a missing client certificate.
  using network_manager_security::KeyManagement;
  TEST_CHECK(network_enterprise::passwordAuthUsable(KeyManagement::Enterprise));
  TEST_CHECK(!network_enterprise::passwordAuthUsable(KeyManagement::EnterpriseSuiteB));
  TEST_CHECK(!network_enterprise::passwordAuthUsable(KeyManagement::Psk));
  TEST_CHECK(!network_enterprise::passwordAuthUsable(KeyManagement::Sae));

  TEST_CHECK(network_enterprise::validate(validCredentials()) == Validation::Ok);

  {
    auto credentials = validCredentials();
    credentials.identity.clear();
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::MissingIdentity);
  }
  {
    auto credentials = validCredentials();
    credentials.password.clear();
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::MissingPassword);
  }
  {
    auto credentials = validCredentials();
    credentials.phase2 = Phase2Auth::Pap; // still PEAP
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::UnsupportedPhase2);
  }
  {
    auto credentials = validCredentials();
    credentials.caCertPath = "certs/ca.pem";
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::CaCertNotAbsolute);
  }

  // Either server-trust anchor alone is accepted; a password with none goes nowhere (below).
  {
    auto credentials = validCredentials();
    credentials.domainSuffixMatch.clear();
    credentials.caCertPath.clear();
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::MissingServerName);

    credentials.caCertPath = "/etc/ssl/certs/ca-certificates.crt";
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::Ok);
  }

  // ca-cert is a byte array holding a NUL-terminated file:// URI. Dropping the
  // scheme makes NM read the path as inline certificate data; dropping the NUL
  // makes it reject the value outright.
  {
    const auto bytes = network_enterprise::caCertUriBytes("/etc/ssl/certs/ca-certificates.crt");
    TEST_CHECK(bytes.back() == 0U);
    TEST_CHECK(toString(bytes) == std::string("file:///etc/ssl/certs/ca-certificates.crt") + '\0');
    TEST_CHECK(bytes.size() == std::string("file:///etc/ssl/certs/ca-certificates.crt").size() + 1U);
  }

  {
    const auto credentials = validCredentials();
    const auto setting = network_enterprise::buildEapSetting(credentials);
    TEST_CHECK(setting.eap.size() == 1U);
    TEST_CHECK(setting.eap.front() == "peap");
    TEST_CHECK(setting.identity == "user@example.edu");
    TEST_CHECK(setting.phase2Auth == "mschapv2");
    TEST_CHECK(setting.password == "secret");
    TEST_CHECK(setting.domainSuffixMatch == "example.edu");
    TEST_CHECK(setting.systemCaCerts);
    TEST_CHECK(setting.caCert.empty());
    TEST_CHECK(setting.anonymousIdentity.empty());
  }

  // An explicit CA path pins that file instead, and must not also request the
  // system store: the two anchors are mutually exclusive in the profile.
  {
    auto credentials = validCredentials();
    credentials.caCertPath = "/etc/ssl/certs/radius-ca.pem";
    credentials.anonymousIdentity = "anonymous@example.edu";
    credentials.eap = EapMethod::Ttls;
    credentials.phase2 = Phase2Auth::Pap;

    const auto setting = network_enterprise::buildEapSetting(credentials);
    TEST_CHECK(setting.eap.front() == "ttls");
    TEST_CHECK(setting.phase2Auth == "pap");
    TEST_CHECK(setting.anonymousIdentity == "anonymous@example.edu");
    TEST_CHECK(!setting.systemCaCerts);
    TEST_CHECK(toString(setting.caCert) == std::string("file:///etc/ssl/certs/radius-ca.pem") + '\0');
  }

  // EAP-TLS: a client certificate replaces the password and the inner method.
  TEST_CHECK(network_enterprise::eapName(EapMethod::Tls) == "tls");
  TEST_CHECK(network_enterprise::certAuthUsable(KeyManagement::Enterprise));
  TEST_CHECK(network_enterprise::certAuthUsable(KeyManagement::EnterpriseSuiteB));
  TEST_CHECK(!network_enterprise::certAuthUsable(KeyManagement::Psk));
  TEST_CHECK(!network_enterprise::certAuthUsable(KeyManagement::Sae));
  TEST_CHECK(!network_enterprise::certAuthUsable(KeyManagement::Owe));

  TEST_CHECK(network_enterprise::validate(validTlsCredentials()) == Validation::Ok);
  {
    auto credentials = validTlsCredentials();
    credentials.identity.clear();
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::MissingIdentity);
  }
  {
    auto credentials = validTlsCredentials();
    credentials.clientCertPath.clear();
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::MissingClientCert);
  }
  {
    auto credentials = validTlsCredentials();
    credentials.clientCertPath = "certs/user.p12";
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::ClientCertNotAbsolute);
  }
  {
    auto credentials = validTlsCredentials();
    credentials.privateKeyPath = "user.key";
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::KeyNotAbsolute);
    credentials.privateKeyPath = "/home/user/user.key";
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::Ok);
  }
  {
    auto credentials = validTlsCredentials();
    credentials.caCertPath = "ca.pem";
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::CaCertNotAbsolute);
  }
  // No password and no phase 2 pair is needed (or checked) for a certificate.
  {
    auto credentials = validTlsCredentials();
    credentials.password.clear();
    credentials.phase2 = Phase2Auth::Pap;
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::Ok);
  }
  // A password method ignores the certificate fields.
  {
    auto credentials = validCredentials();
    credentials.clientCertPath = "relative";
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::Ok);
  }

  // PKCS#12: the one file is both the certificate and the key, and an empty
  // key password stays out of the profile.
  {
    const auto credentials = validTlsCredentials();
    const auto setting = network_enterprise::buildEapSetting(credentials);
    TEST_CHECK(setting.eap.size() == 1U);
    TEST_CHECK(setting.eap.front() == "tls");
    TEST_CHECK(setting.identity == "user@example.edu");
    TEST_CHECK(setting.phase2Auth.empty());
    TEST_CHECK(setting.password.empty());
    const std::string uri = "file://" + credentials.clientCertPath + '\0';
    TEST_CHECK(toString(setting.clientCert) == uri);
    TEST_CHECK(toString(setting.privateKey) == uri);
    TEST_CHECK(setting.privateKeyPassword.empty());
    TEST_CHECK(setting.systemCaCerts);
  }

  // Separate PEM certificate and key, with the key's passphrase.
  {
    auto credentials = validTlsCredentials();
    credentials.clientCertPath = "/certs/user.pem";
    credentials.privateKeyPath = "/certs/user.key";
    credentials.privateKeyPassword = security::SecureBuffer(std::string_view("keypass"));
    credentials.caCertPath = "/certs/ca.pem";
    credentials.anonymousIdentity = "anonymous@example.edu";

    const auto setting = network_enterprise::buildEapSetting(credentials);
    TEST_CHECK(toString(setting.clientCert) == std::string("file:///certs/user.pem") + '\0');
    TEST_CHECK(toString(setting.privateKey) == std::string("file:///certs/user.key") + '\0');
    TEST_CHECK(setting.privateKeyPassword == "keypass");
    TEST_CHECK(!setting.systemCaCerts);
    TEST_CHECK(toString(setting.caCert) == std::string("file:///certs/ca.pem") + '\0');
    TEST_CHECK(setting.anonymousIdentity == "anonymous@example.edu");

    // The profile points at the stored copies, not the chosen files.
    const network_enterprise::CertificatePaths stored{"/store/a.pem", "/store/b.key", "/store/ca.der"};
    const auto copied = network_enterprise::buildEapSetting(credentials, stored);
    TEST_CHECK(toString(copied.clientCert) == std::string("file:///store/a.pem") + '\0');
    TEST_CHECK(toString(copied.privateKey) == std::string("file:///store/b.key") + '\0');
    TEST_CHECK(!copied.systemCaCerts);
    TEST_CHECK(toString(copied.caCert) == std::string("file:///store/ca.der") + '\0');
  }

  // A trusted server certificate is a CA source on its own: the profile reads its stored copy, never the system store.
  {
    auto credentials = validCredentials();
    credentials.trustedServerCert = {0x30, 0x82, 0x01, 0x0a};
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::Ok);
    network_enterprise::CertificatePaths stored = network_enterprise::certificatePaths(credentials);
    TEST_CHECK(stored.caCert.empty());
    stored.caCert = "/store/server.der";
    const auto setting = network_enterprise::buildEapSetting(credentials, stored);
    TEST_CHECK(!setting.systemCaCerts);
    TEST_CHECK(toString(setting.caCert) == std::string("file:///store/server.der") + '\0');
    TEST_CHECK(setting.domainSuffixMatch == "example.edu");

    // A password sign-in with a picked CA file also reads a stored copy.
    auto picked = validCredentials();
    picked.caCertPath = "/home/user/ca.pem";
    TEST_CHECK(network_enterprise::certificatePaths(picked).caCert == "/home/user/ca.pem");
    stored.caCert = "/store/ca.pem";
    TEST_CHECK(toString(network_enterprise::buildEapSetting(picked, stored).caCert)
               == std::string("file:///store/ca.pem") + '\0');
  }

  // Password methods write no certificate keys.
  {
    const auto credentials = validCredentials();
    const auto setting = network_enterprise::buildEapSetting(credentials);
    TEST_CHECK(setting.clientCert.empty());
    TEST_CHECK(setting.privateKey.empty());
    TEST_CHECK(setting.privateKeyPassword.empty());
  }

  // Join failure kinds, one per NMDeviceStateReason (nm-dbus-interface.h).
  TEST_CHECK(joinFailureKind(7) == JoinFailureKind::Rejected);
  TEST_CHECK(joinFailureKind(8) == JoinFailureKind::Rejected);
  TEST_CHECK(joinFailureKind(10) == JoinFailureKind::Rejected);
  TEST_CHECK(joinFailureKind(9) == JoinFailureKind::BadCertificate);
  TEST_CHECK(joinFailureKind(11) == JoinFailureKind::NoAnswer);
  TEST_CHECK(joinFailureKind(53) == JoinFailureKind::NotFound);
  TEST_CHECK(joinFailureKind(5) == JoinFailureKind::NoAddress);
  TEST_CHECK(joinFailureKind(15) == JoinFailureKind::NoAddress);
  TEST_CHECK(joinFailureKind(16) == JoinFailureKind::NoAddress);
  TEST_CHECK(joinFailureKind(17) == JoinFailureKind::NoAddress);
  TEST_CHECK(joinFailureKind(0) == JoinFailureKind::Other);
  TEST_CHECK(joinFailureKind(1) == JoinFailureKind::Other);
  TEST_CHECK(joinFailureKind(6) == JoinFailureKind::Other);
  TEST_CHECK(joinFailureKind(54) == JoinFailureKind::Other);

  // A join NM refuses up front: a rejected setting is the certificate only for a certificate join.
  {
    constexpr std::string_view kInvalid = "org.freedesktop.NetworkManager.Settings.Connection.InvalidProperty";
    constexpr std::string_view kMissing = "org.freedesktop.NetworkManager.Settings.Connection.MissingProperty";
    constexpr std::string_view kSetting = "org.freedesktop.NetworkManager.Settings.Connection.InvalidSetting";
    TEST_CHECK(joinFailureKindForRequestError(kInvalid, true) == JoinFailureKind::BadCertificate);
    TEST_CHECK(joinFailureKindForRequestError(kMissing, true) == JoinFailureKind::BadCertificate);
    TEST_CHECK(joinFailureKindForRequestError(kSetting, true) == JoinFailureKind::BadCertificate);
    TEST_CHECK(joinFailureKindForRequestError(kInvalid, false) == JoinFailureKind::Other);
    TEST_CHECK(joinFailureKindForRequestError("org.freedesktop.DBus.Error.NoReply", false) == JoinFailureKind::NoAnswer);
    TEST_CHECK(joinFailureKindForRequestError("org.freedesktop.DBus.Error.Timeout", true) == JoinFailureKind::NoAnswer);
    TEST_CHECK(
        joinFailureKindForRequestError("org.freedesktop.NetworkManager.PermissionDenied", true) == JoinFailureKind::Other
    );
    TEST_CHECK(joinFailureKindForRequestError("org.freedesktop.DBus.Error.AccessDenied", false) == JoinFailureKind::Other);
    TEST_CHECK(joinFailureKindForRequestError("", true) == JoinFailureKind::Other);
  }

  // Retry advice: the next thing to offer, from what was tried and how it failed.
  using Action = network_enterprise::RetryAdvice::Action;
  const auto advice = [](std::optional<EapMethod> tried, JoinFailureKind kind, bool hasServerChain = false) {
    return network_enterprise::nextMethod(tried, kind, hasServerChain).action;
  };
  // A server the system cannot check: trust it when its chain is known, else the picked file is the fix.
  TEST_CHECK(advice(EapMethod::Peap, JoinFailureKind::UntrustedServer, true) == Action::TrustServer);
  TEST_CHECK(advice(std::nullopt, JoinFailureKind::UntrustedServer, true) == Action::TrustServer);
  TEST_CHECK(advice(EapMethod::Peap, JoinFailureKind::UntrustedServer, false) == Action::ChooseServerFile);
  TEST_CHECK(advice(EapMethod::Tls, JoinFailureKind::UntrustedServer, false) == Action::ChooseServerFile);
  // Only an unknown signer is offered for trust; OpenSSL 3 and 1.1 spellings as wpa_supplicant 2.12 reports them.
  TEST_CHECK(network_enterprise::unknownIssuerVerdict("self-signed certificate in certificate chain"));
  TEST_CHECK(network_enterprise::unknownIssuerVerdict("self signed certificate in certificate chain"));
  TEST_CHECK(network_enterprise::unknownIssuerVerdict("self-signed certificate"));
  TEST_CHECK(network_enterprise::unknownIssuerVerdict("unable to get local issuer certificate"));
  TEST_CHECK(!network_enterprise::unknownIssuerVerdict("certificate has expired"));
  TEST_CHECK(!network_enterprise::unknownIssuerVerdict("Domain suffix mismatch"));
  TEST_CHECK(!network_enterprise::unknownIssuerVerdict("success"));
  TEST_CHECK(!network_enterprise::unknownIssuerVerdict(""));
  TEST_CHECK(advice(EapMethod::Peap, JoinFailureKind::Rejected) == Action::TryTtls);
  TEST_CHECK(advice(EapMethod::Ttls, JoinFailureKind::Rejected) == Action::UseCertificate);
  TEST_CHECK(advice(EapMethod::Tls, JoinFailureKind::Rejected) == Action::ChooseFileAgain);
  // Unknown method (saved profile or password network): a rejection can only be retried as is.
  TEST_CHECK(advice(std::nullopt, JoinFailureKind::Rejected) == Action::TryAgain);
  TEST_CHECK(advice(std::nullopt, JoinFailureKind::BadCertificate) == Action::ChooseFileAgain);
  TEST_CHECK(advice(std::nullopt, JoinFailureKind::NoAnswer) == Action::TryAgain);
  TEST_CHECK(advice(std::nullopt, JoinFailureKind::NotFound) == Action::None);
  TEST_CHECK(advice(std::nullopt, JoinFailureKind::NoAddress) == Action::None);
  TEST_CHECK(advice(std::nullopt, JoinFailureKind::Other) == Action::None);
  for (const auto method : {EapMethod::Peap, EapMethod::Ttls, EapMethod::Tls}) {
    TEST_CHECK(advice(method, JoinFailureKind::BadCertificate) == Action::ChooseFileAgain);
    TEST_CHECK(advice(method, JoinFailureKind::NoAnswer) == Action::TryAgain);
    TEST_CHECK(advice(method, JoinFailureKind::NotFound) == Action::None);
    TEST_CHECK(advice(method, JoinFailureKind::NoAddress) == Action::None);
    TEST_CHECK(advice(method, JoinFailureKind::Other) == Action::None);
  }

  // A password goes to no server that only a public authority vouches for: the server has to have the right name too.
  {
    auto credentials = validCredentials();
    credentials.domainSuffixMatch.clear();
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::MissingServerName);
    credentials.caCertPath = "/etc/ssl/ours.pem";
    TEST_CHECK(network_enterprise::validate(credentials) == Validation::Ok);
    TEST_CHECK(network_enterprise::validate(validTlsCredentials()) == Validation::Ok);
  }
  TEST_CHECK(network_enterprise::serverDomainOf("user@example.edu") == "example.edu");
  TEST_CHECK(network_enterprise::serverDomainOf("user@Student.Example.EDU") == "example.edu");
  TEST_CHECK(network_enterprise::serverDomainOf("user@pcampus.edu.np") == "pcampus.edu.np");
  TEST_CHECK(network_enterprise::serverDomainOf("user@cs.example.ac.uk") == "example.ac.uk");
  TEST_CHECK(network_enterprise::serverDomainOf("user@uni-example.de") == "uni-example.de");
  TEST_CHECK(network_enterprise::serverDomainOf("user@student.tum.de") == "tum.de");
  for (const std::string_view none : {"user", "user@", "user@example", "user@edu.np", "user@.edu", "user@example.edu.", "a@b c.d"}) {
    TEST_CHECK(network_enterprise::serverDomainOf(none).empty());
  }

  return 0;
}
