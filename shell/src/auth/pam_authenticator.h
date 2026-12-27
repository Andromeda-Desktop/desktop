#pragma once

#include "security/secure_buffer.h"

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

class PamAuthenticator {
public:
  struct Result {
    bool success = false;
    // PAM refused the credential itself (wrong password), not a PAM or helper error.
    bool rejected = false;
    // PAM's own text when it sent one (pam_faillock's lockout notice); else, for a failure that is not a rejection,
    // its error string. Empty for a plain wrong password.
    std::string message;
    // The password is right, but the account may only go on with a new one (PAM_NEW_AUTHTOK_REQD).
    bool expired = false;
    // The user left a prompt unanswered: neither a failure nor a refusal.
    bool cancelled = false;
  };

  // A question of the stack beyond the password: a one-time code, a smartcard PIN, a second factor.
  struct Prompt {
    std::string text;
    // What the stack said since the last question ("Code sent to ...").
    std::string notice;
    bool noticeError = false;
  };
  // Runs on the calling thread and may block for the answer; nullopt gives up.
  using Ask = std::function<std::optional<security::SecureBuffer>(const Prompt& prompt)>;

  // The first hidden prompt gets `password`, unless it asks for a one-time code; every other prompt goes to `ask`.
  // A PAM stack that has not answered after `timeout` (a hung module) is killed and counts as a failure; the time the
  // user takes for a prompt does not count.
  [[nodiscard]] Result authenticateCurrentUser(
      std::string_view password, std::string_view service, std::string_view language,
      std::string_view startFailureMessage, std::chrono::milliseconds timeout = std::chrono::seconds(60),
      const Ask& ask = {}
  ) const;
  // A prompt for a one-time code, which must not get the password typed before it.
  [[nodiscard]] static bool asksForCode(std::string_view prompt);
  [[nodiscard]] static std::string currentUsername();
  // Gives the reply pipe the helper got as stdout a descriptor of its own and points stdout at /dev/null: text that a
  // PAM module prints would otherwise mix with the reply, and a right password would be refused. -1 on failure.
  [[nodiscard]] static int moveRepliesOffStdout();
  [[nodiscard]] static int runHelperMode(int argc, char* argv[]);
};
