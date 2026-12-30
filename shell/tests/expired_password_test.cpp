#include "auth/expired_password.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace {

  const expired_password::Texts kTexts{
      .notice = "expired", .next = "new", .repeat = "again", .mismatch = "differ", .failed = "failed"
  };

  struct User {
    std::deque<std::optional<std::string>> answers;
    std::vector<std::string> seen; // "field|notice", with ! for an error

    PamAuthenticator::Ask ask() {
      return [this](const PamAuthenticator::Prompt& prompt) -> std::optional<security::SecureBuffer> {
        seen.push_back(prompt.text + "|" + prompt.notice + (prompt.noticeError ? "!" : ""));
        TEST_CHECK(!answers.empty());
        const auto answer = answers.front();
        answers.pop_front();
        return answer.has_value() ? std::optional(security::SecureBuffer(std::string_view(*answer))) : std::nullopt;
      };
    }
  };

  struct Passwd {
    std::deque<password_change::Result> results;
    std::vector<std::string> changes;

    expired_password::Change change() {
      return [this](std::string& current, std::string& next) {
        changes.push_back(current + ">" + next);
        TEST_CHECK(!results.empty());
        const auto result = results.front();
        results.pop_front();
        return result;
      };
    }
  };

  using Seen = std::vector<std::string>;

  PamAuthenticator::Result renew(User& user, Passwd& passwd) {
    const security::SecureBuffer current(std::string_view("old"));
    return expired_password::renew(current, user.ask(), passwd.change(), kTexts);
  }

  void newPasswordUnlocks() {
    User user{.answers = {"fresh", "fresh"}, .seen = {}};
    Passwd passwd{.results = {{.ok = true}}, .changes = {}};
    TEST_CHECK(renew(user, passwd).success);
    TEST_CHECK(user.seen == Seen({"new|expired", "again|"}));
    TEST_CHECK(passwd.changes == Seen({"old>fresh"}));
  }

  void typoAndRefusalAskAgain() {
    User user{.answers = {"fresh", "frehs", "abc", "abc", "fresh", "fresh"}, .seen = {}};
    Passwd passwd{.results = {{.message = "BAD PASSWORD: it is too short"}, {.ok = true}}, .changes = {}};
    TEST_CHECK(renew(user, passwd).success);
    TEST_CHECK(
        user.seen
        == Seen({"new|expired", "again|", "new|differ!", "again|", "new|BAD PASSWORD: it is too short!", "again|"})
    );
    TEST_CHECK(passwd.changes == Seen({"old>abc", "old>fresh"}));
  }

  void leavingKeepsTheLockAndThePassword() {
    User user{.answers = {"fresh", std::nullopt}, .seen = {}};
    Passwd passwd;
    const auto result = renew(user, passwd);
    TEST_CHECK(result.cancelled && !result.success);
    TEST_CHECK(passwd.changes.empty());
  }

  void refusedCurrentPasswordEnds() {
    User user{.answers = {"fresh", "fresh"}, .seen = {}};
    Passwd passwd{.results = {{.wrongCurrent = true}}, .changes = {}};
    const auto result = renew(user, passwd);
    TEST_CHECK(!result.success && !result.rejected && !result.cancelled && result.expired);
    TEST_CHECK(result.message == "failed");
  }

} // namespace

TEST_MAIN(expired_password) {
  newPasswordUnlocks();
  typoAndRefusalAskAgain();
  leavingKeepsTheLockAndThePassword();
  refusedCurrentPasswordEnds();
  return 0;
}
