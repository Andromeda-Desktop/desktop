#pragma once

#include "dbus/network/network_manager_security.h"
#include "security/secure_buffer.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Credentials and NM setting layout for 802.1X (WPA2/WPA3 Enterprise) Wi-Fi.
// Deliberately free of sdbus types: the mapping from what the user typed to what
// NetworkManager stores is the part worth testing, and it should be testable
// without a bus.
namespace network_enterprise {

  enum class EapMethod : std::uint8_t {
    Peap, // Protected EAP: the eduroam and Windows-domain default.
    Ttls, // Tunneled TLS.
    Tls,  // Client-certificate authentication; no password and no inner method.
  };

  // Inner (phase 2) authentication. Password-based methods only; EAP-in-EAP
  // inner methods use NM's separate "phase2-autheap" property and are out of
  // scope here.
  enum class Phase2Auth : std::uint8_t {
    MsChapV2,
    Pap,
    MsChap,
    Chap,
  };

  // Whether the password-based EAP methods modelled here can satisfy an AP with
  // this key management. The WPA3-Enterprise 192-bit suite is certificate-only:
  // NM refuses to write a profile without "802-1x.client-cert", so it needs
  // EAP-TLS rather than any password the user could type.
  [[nodiscard]] constexpr bool passwordAuthUsable(network_manager_security::KeyManagement kind) noexcept {
    return kind == network_manager_security::KeyManagement::Enterprise;
  }

  // EAP-TLS satisfies plain wpa-eap and the 192-bit suite alike.
  [[nodiscard]] constexpr bool certAuthUsable(network_manager_security::KeyManagement kind) noexcept {
    return kind == network_manager_security::KeyManagement::Enterprise
        || kind == network_manager_security::KeyManagement::EnterpriseSuiteB;
  }

  struct EnterpriseCredentials {
    EapMethod eap = EapMethod::Peap;
    Phase2Auth phase2 = Phase2Auth::MsChapV2;
    std::string identity;
    std::string anonymousIdentity; // Outer identity; omitted from the profile when empty.
    security::SecureBuffer password;
    std::string caCertPath;        // Absolute path; empty means use the system CA store.
    // DER of the server certificate the user trusted on the sign-in sheet; a CA source in place of caCertPath.
    std::vector<std::uint8_t> trustedServerCert;
    std::string domainSuffixMatch; // RADIUS server name suffix to require.
    std::string clientCertPath;    // Tls only. Absolute path to the client certificate or a PKCS#12 bundle.
    std::string privateKeyPath;    // Tls only. Absolute path; empty means the key is inside clientCertPath (PKCS#12).
    security::SecureBuffer privateKeyPassword; // Tls only. Empty for an unencrypted key.

    bool operator==(const EnterpriseCredentials&) const = default;
  };

  enum class Validation : std::uint8_t {
    Ok,
    MissingIdentity,
    MissingPassword,
    UnsupportedPhase2,
    CaCertNotAbsolute,
    MissingClientCert,
    ClientCertNotAbsolute,
    KeyNotAbsolute,
    MissingServerName, // a password for any server that a public authority vouches for
  };

  struct CertificatePaths {
    std::string clientCert;
    std::string privateKey;
    std::string caCert; // Empty means the system CA store.

    bool operator==(const CertificatePaths&) const = default;
  };

  // A PKCS#12 bundle holds certificate and key in one file, so NM gets the same path for both.
  [[nodiscard]] inline CertificatePaths certificatePaths(const EnterpriseCredentials& credentials) {
    return {credentials.clientCertPath,
            credentials.privateKeyPath.empty() ? credentials.clientCertPath : credentials.privateKeyPath,
            credentials.caCertPath};
  }

  [[nodiscard]] inline std::string_view eapName(EapMethod method) noexcept {
    switch (method) {
    case EapMethod::Tls:
      return "tls";
    case EapMethod::Ttls:
      return "ttls";
    case EapMethod::Peap:
      break;
    }
    return "peap";
  }

  [[nodiscard]] inline std::string_view phase2Name(Phase2Auth auth) noexcept {
    switch (auth) {
    case Phase2Auth::Pap:
      return "pap";
    case Phase2Auth::MsChap:
      return "mschap";
    case Phase2Auth::Chap:
      return "chap";
    case Phase2Auth::MsChapV2:
      break;
    }
    return "mschapv2";
  }

  // PEAP's tunnel carries MSCHAPv2 here; PAP/CHAP/MSCHAP are TTLS-only. Offering
  // an impossible pair produces a profile that fails at association time with an
  // error no user can act on, so it is rejected up front.
  [[nodiscard]] inline bool phase2Supported(EapMethod eap, Phase2Auth phase2) noexcept {
    if (eap == EapMethod::Peap) {
      return phase2 == Phase2Auth::MsChapV2;
    }
    return true;
  }

  // What the sign-in server's name ends with, taken from a user name such as `ana@student.example.ac.uk`: the
  // organization's own domain, `example.ac.uk`. Empty when the user name has none.
  [[nodiscard]] inline std::string serverDomainOf(std::string_view identity) {
    const std::size_t at = identity.rfind('@');
    std::string domain(at == std::string_view::npos ? std::string_view{} : identity.substr(at + 1));
    std::vector<std::size_t> starts{0};
    for (std::size_t i = 0; i < domain.size(); ++i) {
      const char ch = domain[i];
      if (ch == '.') {
        if (i == starts.back()) {
          return {};
        }
        starts.push_back(i + 1);
      } else if (ch >= 'A' && ch <= 'Z') {
        domain[i] = static_cast<char>(ch - 'A' + 'a');
      } else if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-')) {
        return {};
      }
    }
    // Under a country, a second part like that of `ac.uk`, `edu.np` or `com.au` is everybody's, not the organization's.
    static constexpr std::array<std::string_view, 24> kShared{"ac",  "ad",   "co",  "com", "ed",  "edu", "go",  "gob",
                                                              "gouv", "gov",  "gr",  "ltd", "mil", "ne",  "net", "nhs",
                                                              "nom",  "or",   "org", "plc", "res", "sch", "school", "univ"};
    const std::size_t parts = starts.size();
    if (parts < 2 || starts.back() == domain.size()) {
      return {};
    }
    const bool country = domain.size() - starts.back() == 2;
    const std::string_view second =
        std::string_view(domain).substr(starts[parts - 2], starts[parts - 1] - 1 - starts[parts - 2]);
    const bool shared = country && std::ranges::contains(kShared, second);
    const std::size_t own = shared ? 3 : 2;
    return parts < own ? std::string{} : domain.substr(starts[parts - own]);
  }

  [[nodiscard]] inline Validation validate(const EnterpriseCredentials& credentials) {
    if (credentials.identity.empty()) {
      return Validation::MissingIdentity;
    }
    if (credentials.eap == EapMethod::Tls) {
      if (credentials.clientCertPath.empty()) {
        return Validation::MissingClientCert;
      }
      if (!credentials.clientCertPath.starts_with('/')) {
        return Validation::ClientCertNotAbsolute;
      }
      if (!credentials.privateKeyPath.empty() && !credentials.privateKeyPath.starts_with('/')) {
        return Validation::KeyNotAbsolute;
      }
    } else {
      if (credentials.password.empty()) {
        return Validation::MissingPassword;
      }
      if (!phase2Supported(credentials.eap, credentials.phase2)) {
        return Validation::UnsupportedPhase2;
      }
      if (credentials.caCertPath.empty() && credentials.trustedServerCert.empty() && credentials.domainSuffixMatch.empty()) {
        return Validation::MissingServerName;
      }
    }
    if (!credentials.caCertPath.empty() && !credentials.caCertPath.starts_with('/')) {
      return Validation::CaCertNotAbsolute;
    }
    return Validation::Ok;
  }

  // NM stores certificate references as a byte array holding a "file://" URI
  // terminated by NUL; a blob without the scheme is read as inline DER/PEM data.
  [[nodiscard]] inline std::vector<std::uint8_t> caCertUriBytes(std::string_view path) {
    constexpr std::string_view kScheme = "file://";
    std::vector<std::uint8_t> bytes;
    bytes.reserve(kScheme.size() + path.size() + 1U);
    for (const char ch : kScheme) {
      bytes.push_back(static_cast<std::uint8_t>(ch));
    }
    for (const char ch : path) {
      bytes.push_back(static_cast<std::uint8_t>(ch));
    }
    bytes.push_back(0U);
    return bytes;
  }

  // Plain mirror of NM's "802-1x" setting. Empty optional-ish fields are omitted
  // by the caller rather than written as empty strings, which NM treats as set.
  struct EapSetting {
    std::vector<std::string> eap;
    std::string identity;
    std::string anonymousIdentity;
    std::string phase2Auth;    // Empty for Tls: no inner method is written.
    std::string_view password; // Into the credentials it was built from; empty for Tls.
    bool systemCaCerts = false;
    std::vector<std::uint8_t> caCert;
    std::string domainSuffixMatch;
    std::vector<std::uint8_t> clientCert; // Tls only.
    std::vector<std::uint8_t> privateKey; // Tls only.
    std::string_view privateKeyPassword;  // Tls only; into the credentials it was built from.

    bool operator==(const EapSetting&) const = default;
  };

  // The setting's passwords view the credentials: they must outlive it. `paths` are the files NM reads, which may be
  // copies of the ones the user chose.
  EapSetting buildEapSetting(EnterpriseCredentials&&, const CertificatePaths&) = delete;
  [[nodiscard]] inline EapSetting buildEapSetting(
      const EnterpriseCredentials& credentials, const CertificatePaths& paths
  ) {
    EapSetting setting;
    setting.eap.emplace_back(eapName(credentials.eap));
    setting.identity = credentials.identity;
    setting.anonymousIdentity = credentials.anonymousIdentity;
    setting.domainSuffixMatch = credentials.domainSuffixMatch;
    if (credentials.eap == EapMethod::Tls) {
      setting.clientCert = caCertUriBytes(paths.clientCert);
      setting.privateKey = caCertUriBytes(paths.privateKey);
      setting.privateKeyPassword = credentials.privateKeyPassword.text();
    } else {
      setting.phase2Auth = std::string(phase2Name(credentials.phase2));
      setting.password = credentials.password.text();
    }
    if (paths.caCert.empty()) {
      setting.systemCaCerts = true;
    } else {
      setting.caCert = caCertUriBytes(paths.caCert);
    }
    return setting;
  }

  EapSetting buildEapSetting(EnterpriseCredentials&&) = delete;
  [[nodiscard]] inline EapSetting buildEapSetting(const EnterpriseCredentials& credentials) {
    return buildEapSetting(credentials, certificatePaths(credentials));
  }

} // namespace network_enterprise
