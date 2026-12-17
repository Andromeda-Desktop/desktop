#include "shell/network/enterprise_certificate.h"
#include "tests/test_check.h"

#include <string>

namespace {

  using network_sign_in::CertificateSummary;
  using network_sign_in::expiryUnixSeconds;
  using network_sign_in::parseCertificateSummary;
  using network_sign_in::suggestedIdentity;
  using network_sign_in::summaryFromRun;

  process::RunResult ran(int exitCode, std::string out, bool timedOut = false) {
    process::RunResult result;
    result.exitCode = exitCode;
    result.out = std::move(out);
    result.timedOut = timedOut;
    return result;
  }

  constexpr const char* kFull =
      R"({"format":"pkcs12","subject_cn":"Asha Rao","email":"asha@campus.edu","issuer_cn":"Campus CA",)"
      R"("not_after":"2027-03-31","has_key":true,"needs_password":false,"wrong_password":false,"is_ca":false})";

} // namespace

int main() {
  {
    const auto summary = parseCertificateSummary(kFull);
    TEST_CHECK(summary.has_value());
    TEST_CHECK(summary->format == "pkcs12");
    TEST_CHECK(summary->subjectCn == "Asha Rao");
    TEST_CHECK(summary->email == "asha@campus.edu");
    TEST_CHECK(summary->issuerCn == "Campus CA");
    TEST_CHECK(summary->notAfter == "2027-03-31");
    TEST_CHECK(summary->hasKey);
    TEST_CHECK(!summary->needsPassword);
    TEST_CHECK(!summary->wrongPassword);
    TEST_CHECK(!summary->isCa);
  }
  {
    const auto locked = parseCertificateSummary(R"({"format":"pkcs12","needs_password":true})");
    TEST_CHECK(locked.has_value());
    TEST_CHECK(locked->needsPassword);
    TEST_CHECK(locked->subjectCn.empty());
    const auto wrong = parseCertificateSummary(R"({"format":"pkcs12","wrong_password":true})");
    TEST_CHECK(wrong.has_value() && wrong->wrongPassword);
    const auto ca = parseCertificateSummary(R"({"format":"pem","is_ca":true,"subject_cn":null})");
    TEST_CHECK(ca.has_value() && ca->isCa && ca->subjectCn.empty());
  }
  TEST_CHECK(!parseCertificateSummary(R"({"error":"unreadable"})").has_value());
  TEST_CHECK(!parseCertificateSummary(R"({"format":"pem","error":"x"})").has_value());
  TEST_CHECK(!parseCertificateSummary(R"({"subject_cn":"no format"})").has_value());
  TEST_CHECK(!parseCertificateSummary("not json").has_value());
  TEST_CHECK(!parseCertificateSummary("").has_value());
  TEST_CHECK(!parseCertificateSummary("[1,2]").has_value());

  TEST_CHECK(summaryFromRun(ran(0, kFull)).has_value());
  TEST_CHECK(!summaryFromRun(ran(1, R"({"error":"unreadable"})")).has_value());
  TEST_CHECK(!summaryFromRun(ran(2, "")).has_value());
  TEST_CHECK(!summaryFromRun(ran(0, kFull, true)).has_value());
  TEST_CHECK(!summaryFromRun(ran(0, "garbage")).has_value());
  // A failed run never yields a summary even when its output parses.
  TEST_CHECK(!summaryFromRun(ran(1, kFull)).has_value());

  {
    CertificateSummary summary;
    summary.subjectCn = "Asha Rao";
    TEST_CHECK(suggestedIdentity(summary) == "Asha Rao");
    summary.email = "asha@campus.edu";
    TEST_CHECK(suggestedIdentity(summary) == "asha@campus.edu");
    TEST_CHECK(suggestedIdentity(CertificateSummary{}).empty());
  }

  TEST_CHECK(expiryUnixSeconds("1970-01-01") == 43200);
  TEST_CHECK(expiryUnixSeconds("2000-02-29") == 951825600);
  TEST_CHECK(!expiryUnixSeconds("2027-02-30").has_value());
  TEST_CHECK(!expiryUnixSeconds("2027-13-01").has_value());
  TEST_CHECK(!expiryUnixSeconds("2027/03/31").has_value());
  TEST_CHECK(!expiryUnixSeconds("27-03-31").has_value());
  TEST_CHECK(!expiryUnixSeconds("").has_value());
  TEST_CHECK(!expiryUnixSeconds("2027-0a-31").has_value());

  return 0;
}
