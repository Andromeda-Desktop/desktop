// The authenticator re-execs /proc/self/exe as its PAM helper: here that is this test. The PAM service name picks what
// the helper plays: a module that hangs, or a stack that asks for a code after the password.
#include "auth/pam_authenticator.h"
#include "auth/pam_prompt_channel.h"
#include "tests/test_check.h"

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace {

  constexpr std::uint8_t kAccepted = 1;
  constexpr std::uint8_t kRejected = 2;
  constexpr std::uint8_t kPrompt = 3;

  std::string readText() {
    std::uint32_t len = 0;
    if (::read(STDIN_FILENO, &len, sizeof(len)) != sizeof(len)) {
      return "<closed>";
    }
    std::string text(len, '\0');
    TEST_CHECK(len == 0 || ::read(STDIN_FILENO, text.data(), len) == static_cast<ssize_t>(len));
    return text;
  }

  void write(std::string& message, std::string_view text) {
    const auto len = static_cast<std::uint32_t>(text.size());
    message.append(reinterpret_cast<const char*>(&len), sizeof(len)).append(text);
  }

  void send(const std::string& message) {
    TEST_CHECK(::write(STDOUT_FILENO, message.data(), message.size()) == static_cast<ssize_t>(message.size()));
  }

  int playHelper(std::string_view service) {
    if (service == "hangs") {
      ::sleep(30);
      return 0;
    }
    const std::string password = readText();
    std::string prompt{static_cast<char>(kPrompt), '\0'};
    write(prompt, "Code sent to your phone");
    write(prompt, "Verification code: ");
    send(prompt);
    const bool ok = password == "secret" && readText() == "123456";
    std::string result{static_cast<char>(ok ? kAccepted : kRejected)};
    write(result, "");
    send(result);
    return ok ? 0 : 1;
  }

  void checkNoChildLeft() { TEST_CHECK(::waitpid(-1, nullptr, WNOHANG) == -1 && errno == ECHILD); }

  void hungHelperIsStopped() {
    const auto start = std::chrono::steady_clock::now();
    const PamAuthenticator::Result result = PamAuthenticator{}.authenticateCurrentUser(
        "secret", "hangs", "C", "helper failed", std::chrono::milliseconds(300)
    );
    TEST_CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    TEST_CHECK(!result.success);
    TEST_CHECK(!result.rejected);
    TEST_CHECK(result.message == "helper failed");
    checkNoChildLeft();
  }

  // The time the user takes for the code is longer than the stack's own limit and does not count against it.
  PamAuthenticator::Result askFor(std::string_view password, std::string_view code) {
    return PamAuthenticator{}.authenticateCurrentUser(
        password, "asks", "C", "helper failed", std::chrono::milliseconds(300),
        [code](const PamAuthenticator::Prompt& prompt) {
          TEST_CHECK(prompt.text == "Verification code: ");
          TEST_CHECK(prompt.notice == "Code sent to your phone");
          TEST_CHECK(!prompt.noticeError);
          PamPromptChannel channel;
          std::jthread user([&channel, code] {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            channel.answer(security::SecureBuffer(code));
          });
          return channel.wait(std::chrono::seconds(10));
        }
    );
  }

  void promptGetsTheUsersAnswer() {
    TEST_CHECK(askFor("secret", "123456").success);
    const PamAuthenticator::Result wrong = askFor("secret", "");
    TEST_CHECK(!wrong.success && wrong.rejected && !wrong.cancelled);
    checkNoChildLeft();
  }

  void unansweredPromptIsNoFailure() {
    PamPromptChannel channel;
    channel.cancel();
    const PamAuthenticator::Result result = PamAuthenticator{}.authenticateCurrentUser(
        "secret", "asks", "C", "helper failed", std::chrono::seconds(5),
        [&channel](const PamAuthenticator::Prompt&) { return channel.wait(std::chrono::seconds(10)); }
    );
    TEST_CHECK(result.cancelled);
    TEST_CHECK(!result.success && !result.rejected);
    checkNoChildLeft();
  }

  void passwordGoesToNoCodePrompt() {
    TEST_CHECK(PamAuthenticator::asksForCode("Verification code: "));
    TEST_CHECK(PamAuthenticator::asksForCode("One-time password (OATH) for `amay': "));
    TEST_CHECK(!PamAuthenticator::asksForCode("Password: "));
    TEST_CHECK(!PamAuthenticator::asksForCode("Password & verification code: "));
    TEST_CHECK(!PamAuthenticator::asksForCode("PIN for Smart card: "));
  }

} // namespace

int main(int argc, char* argv[]) {
  if (argc > 2 && std::string_view(argv[1]) == "pam-helper") {
    return playHelper(argv[2]);
  }
  hungHelperIsStopped();
  promptGetsTheUsersAnswer();
  unansweredPromptIsNoFailure();
  passwordGoesToNoCodePrompt();
  return 0;
}
