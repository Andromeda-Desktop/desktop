#pragma once

#include "auth/pam_authenticator.h"
#include "auth/password_changer.h"
#include "core/sys/secure_wipe.h"
#include "security/secure_buffer.h"

#include <functional>
#include <string>
#include <utility>

// The right password that the system wants replaced before it lets anybody in: ask for a new one twice, change it, and
// count the check as passed. Blocks for the user and for passwd; the texts come translated, so any thread may run it.
namespace expired_password {

  struct Texts {
    std::string notice; // "Your password has expired..."
    std::string next;   // field: the new password
    std::string repeat; // field: the same again
    std::string mismatch;
    std::string failed; // passwd refused and gave no reason
  };

  // password_change::change; it wipes both strings.
  using Change = std::function<password_change::Result(std::string& current, std::string& next)>;

  constexpr int kMaxTries = 5;

  [[nodiscard]] inline PamAuthenticator::Result renew(
      const security::SecureBuffer& current, const PamAuthenticator::Ask& ask, const Change& change, const Texts& texts
  ) {
    std::string notice = texts.notice;
    for (int tries = 0; tries < kMaxTries; ++tries) {
      const auto next = ask({.text = texts.next, .notice = notice, .noticeError = tries > 0});
      if (!next.has_value()) {
        return {.message = {}, .cancelled = true};
      }
      if (next->empty()) {
        continue;
      }
      const auto repeat = ask({.text = texts.repeat, .notice = {}, .noticeError = false});
      if (!repeat.has_value()) {
        return {.message = {}, .cancelled = true};
      }
      if (next->text() != repeat->text()) {
        notice = texts.mismatch;
        continue;
      }
      std::string from(current.text());
      std::string to(next->text());
      password_change::Result result = change(from, to);
      util::secureWipe(from);
      util::secureWipe(to);
      if (result.ok) {
        return {.success = true, .message = {}};
      }
      notice = result.message.empty() ? texts.failed : std::move(result.message);
      if (result.wrongCurrent) {
        // passwd does not take the password the lock just accepted: no new one will change that.
        break;
      }
    }
    return {.message = std::move(notice), .expired = true};
  }

} // namespace expired_password
