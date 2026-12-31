#include "shell/network/enterprise_certificate.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/sys/secure_wipe.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <unistd.h>
#include <utility>
#include <vector>

namespace network_sign_in {

  namespace {

    std::string textOf(const nlohmann::json& object, const char* key) {
      const auto it = object.find(key);
      return it != object.end() && it->is_string() ? it->get<std::string>() : std::string{};
    }

    bool flagOf(const nlohmann::json& object, const char* key) {
      const auto it = object.find(key);
      return it != object.end() && it->is_boolean() && it->get<bool>();
    }

    std::optional<int> number(std::string_view digits) {
      if (digits.empty()) {
        return std::nullopt;
      }
      int value = 0;
      for (const char ch : digits) {
        if (ch < '0' || ch > '9') {
          return std::nullopt;
        }
        value = value * 10 + (ch - '0');
      }
      return value;
    }

  } // namespace

  std::optional<CertificateSummary> parseCertificateSummary(std::string_view json) {
    const nlohmann::json root = nlohmann::json::parse(json, nullptr, false);
    if (!root.is_object() || root.contains("error") || !root.contains("format")) {
      return std::nullopt;
    }
    CertificateSummary summary;
    summary.format = textOf(root, "format");
    summary.subjectCn = textOf(root, "subject_cn");
    summary.email = textOf(root, "email");
    summary.issuerCn = textOf(root, "issuer_cn");
    summary.notAfter = textOf(root, "not_after");
    if (const auto names = root.find("dns_names"); names != root.end() && names->is_array()) {
      for (const auto& name : *names) {
        if (name.is_string()) {
          summary.dnsNames.push_back(name.get<std::string>());
        }
      }
    }
    summary.hasKey = flagOf(root, "has_key");
    summary.needsPassword = flagOf(root, "needs_password");
    summary.wrongPassword = flagOf(root, "wrong_password");
    summary.isCa = flagOf(root, "is_ca");
    summary.selfSigned = flagOf(root, "self_signed");
    return summary;
  }

  std::optional<CertificateSummary> summaryFromRun(const process::RunResult& result) {
    if (result.exitCode != 0 || result.timedOut) {
      return std::nullopt;
    }
    return parseCertificateSummary(result.out);
  }

  std::string suggestedIdentity(const CertificateSummary& summary) {
    return summary.email.empty() ? summary.subjectCn : summary.email;
  }

  std::optional<std::int64_t> expiryUnixSeconds(std::string_view isoDate) {
    if (isoDate.size() != 10 || isoDate[4] != '-' || isoDate[7] != '-') {
      return std::nullopt;
    }
    const auto y = number(isoDate.substr(0, 4));
    const auto m = number(isoDate.substr(5, 2));
    const auto d = number(isoDate.substr(8, 2));
    if (!y || !m || !d) {
      return std::nullopt;
    }
    using namespace std::chrono;
    const year_month_day date{year{*y}, month{static_cast<unsigned>(*m)}, day{static_cast<unsigned>(*d)}};
    if (!date.ok()) {
      return std::nullopt;
    }
    return duration_cast<seconds>(sys_days{date}.time_since_epoch() + hours{12}).count();
  }

  namespace {

    std::optional<std::string> readCertificateFile(const std::string& path) {
      if (::access(kInspectHelper, X_OK) != 0) {
        return std::nullopt;
      }
      std::error_code error;
      const std::uintmax_t size = std::filesystem::file_size(path, error);
      if (error || size > kMaxCertificateBytes) {
        return std::nullopt;
      }
      std::ifstream in(path, std::ios::binary);
      if (!in) {
        return std::nullopt;
      }
      return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

    void runHelper(
        std::string bytes, std::string keyPassword, std::function<void(std::optional<CertificateSummary>)> done
    ) {
      process::RunOptions options;
      options.timeout = std::chrono::seconds(10);
      options.stdinData = std::move(bytes);
      if (!keyPassword.empty()) {
        options.extraInputs.push_back({.fd = 4, .data = std::move(keyPassword)});
      }
      auto shared = std::make_shared<std::function<void(std::optional<CertificateSummary>)>>(std::move(done));
      const bool started = process::runAsync(
          std::vector<std::string>{kInspectHelper, "cert"},
          process::RunCallbacks{.onExit =
                                    [shared](const process::RunResult& result) {
                                      DeferredCall::callLater(
                                          [shared, summary = summaryFromRun(result)] { (*shared)(summary); }
                                      );
                                    }},
          std::move(options)
      );
      if (!started) {
        (*shared)(std::nullopt);
      }
    }

  } // namespace

  void inspectCertificate(
      const std::string& path, std::string_view keyPassword, std::function<void(std::optional<CertificateSummary>)> done
  ) {
    BlockingPool::instance().run(
        path, [path, password = std::string(keyPassword), done = std::move(done)] mutable {
          std::optional<std::string> bytes = readCertificateFile(path);
          DeferredCall::callLater([bytes = std::move(bytes), password = std::move(password),
                                   done = std::move(done)] mutable {
            if (!bytes.has_value()) {
              util::secureWipe(password);
              done(std::nullopt);
              return;
            }
            runHelper(std::move(*bytes), std::move(password), std::move(done));
          });
        }
    );
  }

  void inspectCertificateBytes(std::string bytes, std::function<void(std::optional<CertificateSummary>)> done) {
    runHelper(std::move(bytes), {}, std::move(done));
  }

} // namespace network_sign_in
