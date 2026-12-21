#pragma once

#include "core/process/process.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace network_sign_in {

  inline constexpr auto kInspectHelper = "/usr/lib/andromeda/andromeda-inspect";

  // What `andromeda-inspect cert` reports about a certificate file. The fields the file does not hold stay empty.
  struct CertificateSummary {
    std::string format; // pkcs12, pem or der
    std::string subjectCn;
    std::string email;
    std::string issuerCn;
    std::string notAfter; // YYYY-MM-DD
    std::vector<std::string> dnsNames;
    bool hasKey = false;
    bool needsPassword = false;
    bool wrongPassword = false;
    bool isCa = false;
    bool selfSigned = false;

    bool operator==(const CertificateSummary&) const = default;
  };

  // The helper's JSON line; nothing when it is not a certificate summary (an {"error": ...} line, or garbage).
  [[nodiscard]] std::optional<CertificateSummary> parseCertificateSummary(std::string_view json);

  // The summary of a finished helper run: only an exit code of 0 carries one.
  [[nodiscard]] std::optional<CertificateSummary> summaryFromRun(const process::RunResult& result);

  // The sign-in name a certificate suggests: its e-mail address, else its common name.
  [[nodiscard]] std::string suggestedIdentity(const CertificateSummary& summary);

  // Noon UTC of a YYYY-MM-DD date, so any local zone shows the same month; nothing for an invalid date.
  [[nodiscard]] std::optional<std::int64_t> expiryUnixSeconds(std::string_view isoDate);

  // Largest file the helper reads.
  inline constexpr std::uintmax_t kMaxCertificateBytes = 8U << 20;

  // Reads the file off the main thread and runs the helper on it, with the key password on its fd 4 when there is one.
  // `done` runs once on the main loop with the summary, or nothing when the file is unreadable or too large, the
  // helper is missing or failed, or the file is not a certificate.
  void inspectCertificate(
      const std::string& path, std::string_view keyPassword, std::function<void(std::optional<CertificateSummary>)> done
  );

  // The same for certificate bytes already in memory (DER or PEM, no password): no file is read. `done` runs once on
  // the main loop with the summary, or nothing when the helper is missing or failed or the bytes are not a certificate.
  void inspectCertificateBytes(std::string bytes, std::function<void(std::optional<CertificateSummary>)> done);

} // namespace network_sign_in
