#include "auth/pam_authenticator.h"

#include "auth/fingerprint_hold.h"
#include "core/lazy_library.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/sys/secure_wipe.h"
#include "i18n/i18n.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <pthread.h>
#include <poll.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

// clang-format off
#define PAM_FUNCTIONS(X) \
  X(pam_acct_mgmt) X(pam_authenticate) X(pam_end) X(pam_setcred) X(pam_start) X(pam_strerror)
// clang-format on
LAZY_LIBRARY(PamApi, pam, LAZY_SONAME_PAM, PAM_FUNCTIONS)

namespace {

  constexpr Logger kLog("pam");

  constexpr std::size_t kMaxPamMessageBytes = 4096;
  constexpr std::size_t kMaxPasswordBytes = 64 * 1024;

  struct PamConversationData {
    std::string_view password;
    bool passwordSent = false;
    // Answers every prompt but the password's; empty = none can be answered.
    PamAuthenticator::Ask ask;
    std::string notice;
    bool noticeError = false;
  };

  struct PamHandle {
    pam_handle_t* h = nullptr;
    int lastRc = PAM_SUCCESS;

    PamHandle() = default;
    PamHandle(const PamHandle&) = delete;
    PamHandle& operator=(const PamHandle&) = delete;

    ~PamHandle() {
      if (h != nullptr) {
        pam().pam_end(h, lastRc);
      }
    }
  };

  void freeReplies(pam_response* replies, int count) {
    for (int i = 0; i < count; ++i) {
      if (replies[i].resp != nullptr) {
        util::secureWipe(replies[i].resp, std::strlen(replies[i].resp));
        std::free(replies[i].resp);
      }
    }
    std::free(replies);
  }

  // PAM frees the copy.
  [[nodiscard]] char* pamReply(std::string_view text) {
    auto* copy = static_cast<char*>(std::calloc(text.size() + 1, 1));
    if (copy != nullptr) {
      std::ranges::copy(text, copy);
    }
    return copy;
  }

  int pamConversation(int numMsg, const pam_message** msg, pam_response** response, void* appdataPtr) {
    if (numMsg <= 0 || msg == nullptr || response == nullptr || appdataPtr == nullptr) {
      return PAM_CONV_ERR;
    }

    auto* data = static_cast<PamConversationData*>(appdataPtr);
    auto* replies = static_cast<pam_response*>(std::calloc(static_cast<std::size_t>(numMsg), sizeof(pam_response)));
    if (replies == nullptr) {
      return PAM_BUF_ERR;
    }
    const auto fail = [replies, numMsg](int code) {
      freeReplies(replies, numMsg);
      return code;
    };

    for (int i = 0; i < numMsg; ++i) {
      if (msg[i] == nullptr) {
        return fail(PAM_CONV_ERR);
      }
      const std::string_view text = msg[i]->msg != nullptr ? msg[i]->msg : "";

      switch (msg[i]->msg_style) {
      case PAM_PROMPT_ECHO_OFF:
        if (!data->passwordSent && !PamAuthenticator::asksForCode(text)) {
          replies[i].resp = pamReply(data->password);
          data->passwordSent = true;
          break;
        }
        [[fallthrough]];
      case PAM_PROMPT_ECHO_ON: {
        if (!data->ask) {
          return fail(PAM_CONV_ERR);
        }
        const auto answer = data->ask(
            {.text = StringUtils::truncateUtf8(std::string(text), kMaxPamMessageBytes),
             .notice = std::exchange(data->notice, {}),
             .noticeError = std::exchange(data->noticeError, false)}
        );
        if (!answer.has_value()) {
          return fail(PAM_CONV_ERR);
        }
        replies[i].resp = pamReply(answer->text());
        break;
      }
      case PAM_ERROR_MSG:
      case PAM_TEXT_INFO:
        if (!text.empty() && data->notice.size() < kMaxPamMessageBytes) {
          data->notice.append(data->notice.empty() ? "" : " ").append(text);
          data->notice = StringUtils::truncateUtf8(data->notice, kMaxPamMessageBytes);
          data->noticeError = data->noticeError || msg[i]->msg_style == PAM_ERROR_MSG;
        }
        continue;
      default:
        return fail(PAM_CONV_ERR);
      }

      if (replies[i].resp == nullptr) {
        return fail(PAM_BUF_ERR);
      }
    }

    *response = replies;
    return PAM_SUCCESS;
  }

  [[nodiscard]] bool writeAll(int fd, const void* data, std::size_t len) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t remaining = len;
    while (remaining > 0) {
      const ssize_t n = ::write(fd, bytes, remaining);
      if (n > 0) {
        bytes += static_cast<std::size_t>(n);
        remaining -= static_cast<std::size_t>(n);
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else {
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] bool readAll(int fd, void* data, std::size_t len) {
    auto* bytes = static_cast<std::uint8_t*>(data);
    std::size_t remaining = len;
    while (remaining > 0) {
      const ssize_t n = ::read(fd, bytes, remaining);
      if (n > 0) {
        bytes += static_cast<std::size_t>(n);
        remaining -= static_cast<std::size_t>(n);
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else {
        return false;
      }
    }
    return true;
  }

  void closeFd(int& fd) {
    if (fd >= 0) {
      (void)::close(fd);
      fd = -1;
    }
  }

  void closePipe(int (&pipeFds)[2]) {
    closeFd(pipeFds[0]);
    closeFd(pipeFds[1]);
  }

  [[nodiscard]] bool moveFdAboveStdio(int& fd) {
    if (fd > STDERR_FILENO) {
      return true;
    }

    int movedFd = -1;
    do {
      movedFd = ::fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    } while (movedFd < 0 && errno == EINTR);
    if (movedFd < 0) {
      return false;
    }

    closeFd(fd);
    fd = movedFd;
    return true;
  }

  [[nodiscard]] bool createPipe(int (&pipeFds)[2]) {
    if (::pipe2(pipeFds, O_CLOEXEC) != 0 || !moveFdAboveStdio(pipeFds[0]) || !moveFdAboveStdio(pipeFds[1])) {
      closePipe(pipeFds);
      return false;
    }
    return true;
  }

  [[nodiscard]] bool sendPassword(int fd, std::string_view password) {
    sigset_t pipeMask;
    sigset_t previousMask;
    sigset_t pendingMask;
    if (::sigemptyset(&pipeMask) != 0
        || ::sigaddset(&pipeMask, SIGPIPE) != 0
        || ::pthread_sigmask(SIG_BLOCK, &pipeMask, &previousMask) != 0) {
      return false;
    }

    if (::sigpending(&pendingMask) != 0) {
      (void)::pthread_sigmask(SIG_SETMASK, &previousMask, nullptr);
      return false;
    }
    const int wasPending = ::sigismember(&pendingMask, SIGPIPE);
    if (wasPending < 0) {
      (void)::pthread_sigmask(SIG_SETMASK, &previousMask, nullptr);
      return false;
    }

    const auto len = static_cast<std::uint32_t>(password.size());
    errno = 0;
    const bool sent = writeAll(fd, &len, sizeof(len)) && (len == 0 || writeAll(fd, password.data(), len));
    const int writeError = errno;

    bool restoreSafe = true;
    if (!sent && writeError == EPIPE && wasPending == 0) {
      const timespec timeout{};
      int receivedSignal = -1;
      do {
        receivedSignal = ::sigtimedwait(&pipeMask, nullptr, &timeout);
      } while (receivedSignal < 0 && errno == EINTR);
      restoreSafe = receivedSignal == SIGPIPE || (receivedSignal < 0 && errno == EAGAIN);
    }

    if (!restoreSafe || ::pthread_sigmask(SIG_SETMASK, &previousMask, nullptr) != 0) {
      return false;
    }
    return sent;
  }

  // What the helper writes first in each message to the shell.
  enum class Reply : std::uint8_t { Error, Accepted, Rejected, Prompt, Expired };

  [[nodiscard]] bool writeText(int fd, std::string_view text) {
    const auto len = static_cast<std::uint32_t>(std::min(text.size(), kMaxPamMessageBytes));
    return writeAll(fd, &len, sizeof(len)) && (len == 0 || writeAll(fd, text.data(), len));
  }

  [[nodiscard]] bool readText(int fd, std::string& text) {
    std::uint32_t len = 0;
    if (!readAll(fd, &len, sizeof(len)) || len > kMaxPamMessageBytes) {
      return false;
    }
    text.resize(len);
    return len == 0 || readAll(fd, text.data(), len);
  }

  [[nodiscard]] bool writeResult(int fd, const PamAuthenticator::Result& result) {
    const Reply reply = result.success ? Reply::Accepted
        : result.rejected              ? Reply::Rejected
        : result.expired               ? Reply::Expired
                                       : Reply::Error;
    return writeAll(fd, &reply, sizeof(reply)) && writeText(fd, result.message);
  }

  [[nodiscard]] std::optional<security::SecureBuffer> readSecret(int fd) {
    std::uint32_t len = 0;
    if (!readAll(fd, &len, sizeof(len)) || len > kMaxPasswordBytes) {
      return std::nullopt;
    }
    security::SecureBuffer secret(static_cast<std::size_t>(len));
    if (len > 0 && !readAll(fd, secret.bytes().data(), len)) {
      return std::nullopt;
    }
    return secret;
  }

  // Where the helper answers the shell; runHelperMode moves it off stdout.
  int g_replyFd = STDOUT_FILENO;

  // The helper's side of a prompt: the question goes to the shell, the answer comes back as the password did.
  [[nodiscard]] std::optional<security::SecureBuffer> askShell(const PamAuthenticator::Prompt& prompt) {
    const Reply reply = Reply::Prompt;
    const std::uint8_t error = prompt.noticeError ? 1 : 0;
    if (!writeAll(g_replyFd, &reply, sizeof(reply)) || !writeAll(g_replyFd, &error, sizeof(error))
        || !writeText(g_replyFd, prompt.notice) || !writeText(g_replyFd, prompt.text)) {
      return std::nullopt;
    }
    return readSecret(STDIN_FILENO);
  }

  // Waits until fd is readable or the deadline passes.
  [[nodiscard]] bool readableBefore(int fd, std::chrono::steady_clock::time_point deadline) {
    for (;;) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      if (left.count() <= 0) {
        return false;
      }
      pollfd pfd{.fd = fd, .events = POLLIN, .revents = 0};
      const int n = ::poll(&pfd, 1, static_cast<int>(left.count()));
      if (n > 0) {
        return true;
      }
      if (n < 0 && errno != EINTR) {
        return false;
      }
    }
  }

  // Reads the helper's next message; `prompt` is set when it is a question, else `result` is.
  [[nodiscard]] bool
  readReply(int fd, PamAuthenticator::Result& result, std::optional<PamAuthenticator::Prompt>& prompt) {
    Reply reply{};
    prompt.reset();
    if (!readAll(fd, &reply, sizeof(reply)) || reply > Reply::Expired) {
      return false;
    }
    if (reply == Reply::Prompt) {
      std::uint8_t error = 0;
      prompt.emplace();
      if (!readAll(fd, &error, sizeof(error)) || !readText(fd, prompt->notice) || !readText(fd, prompt->text)) {
        return false;
      }
      prompt->noticeError = error != 0;
      return true;
    }
    result.success = reply == Reply::Accepted;
    result.rejected = reply == Reply::Rejected;
    result.expired = reply == Reply::Expired;
    return readText(fd, result.message);
  }

  // Debian's common-auth cannot count failures, so its lock stack has a second service that records one with
  // pam_faillock (session/pam.d/debian). Without that file the stack itself counts, as Arch's system-auth does.
  void recordRejection(const std::string& service, const std::string& user) {
    const std::string failedService = service + "-failed";
    if (::access(("/etc/pam.d/" + failedService).c_str(), F_OK) != 0) {
      return;
    }
    PamConversationData convData;
    const pam_conv conv = {.conv = &pamConversation, .appdata_ptr = &convData};
    PamHandle pamh;
    pamh.lastRc = pam().pam_start(failedService.c_str(), user.c_str(), &conv, &pamh.h);
    if (pamh.lastRc != PAM_SUCCESS || pamh.h == nullptr) {
      kLog.error("cannot record the wrong password: pam_start '{}' rc={}", failedService, pamh.lastRc);
      return;
    }
    // Always a failure: the service ends in pam_deny.
    pamh.lastRc = pam().pam_authenticate(pamh.h, 0);
    kLog.debug("recorded a wrong password through '{}'", failedService);
  }

  [[nodiscard]] PamAuthenticator::Result authenticateDirect(std::string_view password, std::string_view service) {
    std::string user = PamAuthenticator::currentUsername();
    if (user.empty()) {
      return PamAuthenticator::Result{.success = false, .message = i18n::tr("auth.pam.user-unavailable")};
    }

    PamConversationData convData{.password = password, .ask = &askShell};
    pam_conv conv = {
        .conv = &pamConversation,
        .appdata_ptr = &convData,
    };

    kLog.debug("authenticating user='{}' service='{}'", Private{user}, service);

    PamHandle pamh;
    const std::string serviceName(service);
    const int startRc = pam().pam_start(serviceName.c_str(), user.c_str(), &conv, &pamh.h);
    if (startRc != PAM_SUCCESS || pamh.h == nullptr) {
      kLog.error(
          "pam_start failed rc={} ({})", startRc, pamh.h != nullptr ? pam().pam_strerror(pamh.h, startRc) : "no handle"
      );
      return PamAuthenticator::Result{.success = false, .message = i18n::tr("auth.pam.start-failed")};
    }

    int rc = PAM_SUCCESS;
    {
      const FingerprintHold hold(serviceName);
      rc = pam().pam_authenticate(pamh.h, 0);
    }
    kLog.debug("pam_authenticate rc={} ({})", rc, pam().pam_strerror(pamh.h, rc));
    if (rc == PAM_SUCCESS) {
      // An unprivileged locker can't read /etc/shadow for the account stack, so
      // ignore PAM_AUTHINFO_UNAVAIL; pam_authenticate already proved identity.
      const int acctRc = pam().pam_acct_mgmt(pamh.h, 0);
      kLog.debug("pam_acct_mgmt rc={} ({})", acctRc, pam().pam_strerror(pamh.h, acctRc));
      if (acctRc != PAM_SUCCESS && acctRc != PAM_AUTHINFO_UNAVAIL) {
        rc = acctRc;
      }
    }
    const char* err = pam().pam_strerror(pamh.h, rc);
    const std::string errStr = err != nullptr ? err : i18n::tr("auth.pam.authentication-failed");
    pamh.lastRc = rc;

    if (rc == PAM_SUCCESS) {
      // A credential-provider failure must not reject an otherwise valid unlock.
      const int credRc = pam().pam_setcred(pamh.h, PAM_REFRESH_CRED);
      kLog.debug("pam_setcred PAM_REFRESH_CRED rc={} ({})", credRc, pam().pam_strerror(pamh.h, credRc));
      pamh.lastRc = credRc;
      if (credRc != PAM_SUCCESS) {
        kLog.warn(
            "credential refresh failed for user='{}' rc={} ({})", Private{user}, credRc, pam().pam_strerror(pamh.h, credRc)
        );
      }
    }

    if (rc == PAM_SUCCESS) {
      kLog.debug("authentication succeeded for user='{}'", Private{user});
      return PamAuthenticator::Result{.success = true, .message = {}};
    }

    kLog.warn("authentication failed for user='{}' rc={} ({})", Private{user}, rc, errStr);
    const bool rejected = rc == PAM_AUTH_ERR || rc == PAM_MAXTRIES;
    if (rejected) {
      recordRejection(serviceName, user);
    }
    return PamAuthenticator::Result{
        .success = false,
        .rejected = rejected,
        .message = !convData.notice.empty() ? convData.notice : (rejected ? std::string{} : errStr),
        // pam_authenticate never returns it: the password itself passed.
        .expired = rc == PAM_NEW_AUTHTOK_REQD,
    };
  }

} // namespace

PamAuthenticator::Result PamAuthenticator::authenticateCurrentUser(
    std::string_view password, std::string_view service, std::string_view language, std::string_view startFailureMessage,
    std::chrono::milliseconds timeout, const Ask& ask
) const {
  // Re-exec before invoking PAM so the helper cannot inherit locked library
  // state from the shell's other threads.
  const auto fail = [startFailureMessage] {
    return Result{.success = false, .message = std::string(startFailureMessage)};
  };

  if (password.size() > kMaxPasswordBytes || service.empty() || language.empty()) {
    return fail();
  }

  std::string serviceCopy(service);
  std::string languageCopy(language);

  int inPipe[2] = {-1, -1};
  int outPipe[2] = {-1, -1};
  if (!createPipe(inPipe)) {
    return fail();
  }
  if (!createPipe(outPipe)) {
    closePipe(inPipe);
    return fail();
  }

  const auto child = process::spawn({
      .argv = {"andromeda-shell", "pam-helper", serviceCopy, languageCopy},
      .path = "/proc/self/exe",
      .fds = {{inPipe[0], STDIN_FILENO}, {outPipe[1], STDOUT_FILENO}},
  });
  if (!child) {
    closePipe(inPipe);
    closePipe(outPipe);
    return fail();
  }
  const pid_t pid = child->pid;

  closeFd(inPipe[0]);
  closeFd(outPipe[1]);

  Result result;
  bool sentOk = sendPassword(inPipe[1], password);
  bool readOk = false;
  bool cancelled = false;
  while (sentOk && !readOk && !cancelled) {
    // The helper writes a whole message at once, so its first byte is the answer.
    if (!readableBefore(outPipe[0], std::chrono::steady_clock::now() + timeout)) {
      kLog.warn("pam helper gave no answer within {} ms; stopping it", timeout.count());
      break;
    }
    std::optional<Prompt> prompt;
    if (!readReply(outPipe[0], result, prompt)) {
      break;
    }
    if (!prompt.has_value()) {
      readOk = true;
      break;
    }
    kLog.debug("the stack asks: '{}'", prompt->text);
    const auto answer = ask ? ask(*prompt) : std::nullopt;
    cancelled = !answer.has_value();
    sentOk = cancelled || sendPassword(inPipe[1], answer->text());
  }
  if (!readOk) {
    (void)::kill(pid, SIGKILL);
  }
  closeFd(inPipe[1]);
  closeFd(outPipe[0]);

  int status = 0;
  pid_t waitResult = -1;
  do {
    waitResult = ::waitpid(pid, &status, 0);
  } while (waitResult < 0 && errno == EINTR);

  if (cancelled) {
    kLog.info("the user left a prompt of the stack unanswered");
    return Result{.message = {}, .cancelled = true};
  }

  const bool exited = waitResult == pid && WIFEXITED(status);
  const int exitCode = exited ? WEXITSTATUS(status) : -1;
  const bool statusOk = readOk && (exitCode == 0 || exitCode == 1) && ((exitCode == 0) == result.success);
  if (!sentOk || !statusOk) {
    kLog.warn(
        "pam helper failed (sent={} read={} waited={} exited={} status={})", sentOk, readOk, waitResult == pid, exited,
        exitCode
    );
    return fail();
  }

  return result;
}

int PamAuthenticator::moveRepliesOffStdout() {
  // Close-on-exec: a program that a module starts must not hold the pipe either.
  const int replies = ::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
  if (replies < 0) {
    return -1;
  }
  const int nowhere = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
  const bool moved = nowhere >= 0 && ::dup2(nowhere, STDOUT_FILENO) == STDOUT_FILENO;
  if (nowhere >= 0) {
    ::close(nowhere);
  }
  if (!moved) {
    ::close(replies);
    return -1;
  }
  return replies;
}

int PamAuthenticator::runHelperMode(int argc, char* argv[]) {
  if (argc != 4 || argv[2][0] == '\0' || argv[3][0] == '\0') {
    return 2;
  }

  const std::string_view service = argv[2];
  const std::string_view language = argv[3];
  i18n::Service::instance().init(language);
  if (i18n::Service::instance().language() != language) {
    return 2;
  }

  g_replyFd = moveRepliesOffStdout();
  if (g_replyFd < 0) {
    return 2;
  }

  auto password = readSecret(STDIN_FILENO);
  if (!password.has_value()) {
    return 2;
  }

  Result result = authenticateDirect(password->text(), service);
  password->clear();

  if (!writeResult(g_replyFd, result)) {
    return 2;
  }
  return result.success ? 0 : 1;
}

bool PamAuthenticator::asksForCode(std::string_view prompt) {
  std::string text(prompt);
  std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  // pam_google_authenticator's forward_pass takes the password and the code in one answer.
  if (text.contains("password &")) {
    return false;
  }
  return std::ranges::any_of(
      std::array{"verification code", "one-time", "passcode", "otp"},
      [&text](const char* word) { return text.contains(word); }
  );
}

std::string PamAuthenticator::currentUsername() {
  const uid_t uid = getuid();
  passwd pwd{};
  passwd* result = nullptr;
  std::vector<char> buf(4096);

  while (true) {
    const int rc = getpwuid_r(uid, &pwd, buf.data(), buf.size(), &result);
    if (rc == 0 && result != nullptr) {
      return std::string(result->pw_name != nullptr ? result->pw_name : "");
    }
    if (rc != ERANGE) {
      return {};
    }
    buf.resize(buf.size() * 2);
    if (buf.size() > 1 << 20) {
      return {};
    }
  }
}
