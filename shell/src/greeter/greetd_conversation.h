#pragma once

#include "greeter/greetd_client.h"

#include <cstdint>
#include <optional>

// The login conversation with greetd. greetd is strictly one request, one reply: Creating -> (Waiting) -> Posting ->
// Starting, or Cancelling -> Creating after a wrong password. It does no I/O: the owner sends what a step asks for and
// reports a failed write with sendFailed().
class GreetdConversation {
public:
  enum class Phase : std::uint8_t {
    Idle,
    Creating,
    Waiting, // for the password
    Posting,
    Starting,
    Cancelling, // the reply starts the next session
    Superseded, // the user changed while create_session is unanswered: its reply is dropped, its session cancelled
    Dropping,   // cancelling a session that cannot start; the next one waits for the retry and counts as a refusal
  };
  enum class Send : std::uint8_t {
    None,
    Create,
    Password,
    Acknowledge, // the empty answer to an info or error line
    Start,
    Cancel,
  };
  enum class Say : std::uint8_t {
    None,
    Prompt, // greetd asks for the password
    Line,   // the text of the reply
    WrongPassword,
    CheckFailed,
    StartFailed,
    Retrying, // holds until the next Prompt
    NoSession,
    NoUser,
    Exit, // the session runs
  };
  struct Step {
    Send send = Send::None;
    Say say = Say::None;
  };
  // What the owner has at the time of the step.
  struct Have {
    bool user = false;
    bool password = false;
    bool session = false; // an installed session is chosen
  };

  static constexpr std::int64_t kRetryDelayMs = 1000;
  static constexpr int kMaxRefused = 3;

  [[nodiscard]] Phase phase() const noexcept { return m_phase; }
  // The password is being checked or was right: neither the user nor the password may change.
  [[nodiscard]] bool checking() const noexcept { return m_phase == Phase::Posting || m_phase == Phase::Starting; }
  // When retry() has something to do. A refused session is dropped first, however long greetd takes for that.
  [[nodiscard]] std::optional<std::int64_t> retryAt() const noexcept {
    return m_phase == Phase::Idle ? m_retryAt : std::nullopt;
  }
  [[nodiscard]] int refused() const noexcept { return m_refused; }
  // greetd refuses every session: only a fresh greeter session helps.
  [[nodiscard]] bool givenUp() const noexcept { return m_refused > kMaxRefused; }

  Step start(Have have) noexcept { return create(have); }

  // Enter: a password typed before greetd asks for it goes out with the prompt.
  Step submit(Have have) noexcept {
    if (!have.password || checking()) {
      return {};
    }
    if (m_phase == Phase::Waiting) {
      return post();
    }
    m_submitQueued = true;
    return {};
  }
  void withdraw() noexcept { m_submitQueued = false; }

  // A new user needs a new PAM conversation. The caller checks checking() first and has set the user.
  Step switchUser(Have have) noexcept {
    if (checking()) {
      return {};
    }
    m_submitQueued = false;
    switch (m_phase) {
    case Phase::Idle:
      return create(have);
    case Phase::Creating:
      m_phase = Phase::Superseded;
      return {};
    case Phase::Waiting:
      return cancel(Phase::Cancelling);
    case Phase::Posting:
    case Phase::Starting:
    case Phase::Cancelling:
    case Phase::Superseded:
    case Phase::Dropping:
      return {};
    }
    return {};
  }

  // The retry timer, while the connection stands.
  Step retry(std::int64_t nowMs, Have have) noexcept {
    const auto due = retryAt();
    return due.has_value() && nowMs >= *due ? create(have) : Step{};
  }

  Step reply(const GreetdResponse& response, std::int64_t nowMs, Have have) noexcept {
    if (m_phase == Phase::Superseded) {
      return response.type == GreetdResponseType::Error ? create(have) : cancel(Phase::Cancelling);
    }
    switch (response.type) {
    case GreetdResponseType::AuthMessage:
      return ask(response.authMessage, have);
    case GreetdResponseType::Success:
      return succeed(nowMs, have);
    case GreetdResponseType::Error:
      return fail(response.error, nowMs, have);
    }
    return {};
  }

  // The write of the last step failed: greetd answers nothing.
  void sendFailed() noexcept { m_phase = Phase::Idle; }

private:
  Step create(Have have) noexcept {
    m_retryAt.reset();
    if (!have.user) {
      m_phase = Phase::Idle;
      return {.send = Send::None, .say = Say::NoUser};
    }
    m_phase = Phase::Creating;
    return {.send = Send::Create};
  }

  Step post() noexcept {
    m_submitQueued = false;
    m_phase = Phase::Posting;
    return {.send = Send::Password};
  }

  Step cancel(Phase phase, Say say = Say::None) noexcept {
    m_phase = phase;
    return {.send = Send::Cancel, .say = say};
  }

  void refuse(std::int64_t nowMs) noexcept {
    ++m_refused;
    m_retryAt = nowMs + kRetryDelayMs;
  }

  Step ask(const GreetdAuthMessage& message, Have have) noexcept {
    if (message.type != GreetdAuthMessageType::Secret && message.type != GreetdAuthMessageType::Visible) {
      return {.send = Send::Acknowledge, .say = message.message.empty() ? Say::None : Say::Line};
    }
    m_phase = Phase::Waiting;
    m_refused = 0;
    Step step;
    if (m_submitQueued && have.password) {
      step = post();
    }
    m_submitQueued = false;
    step.say = Say::Prompt;
    return step;
  }

  Step succeed(std::int64_t nowMs, Have have) noexcept {
    switch (m_phase) {
    case Phase::Cancelling:
    case Phase::Superseded:
      return create(have);
    case Phase::Dropping:
      m_phase = Phase::Idle;
      return {};
    case Phase::Starting:
      return {.send = Send::None, .say = Say::Exit};
    case Phase::Idle:
    case Phase::Creating:
    case Phase::Waiting:
    case Phase::Posting:
      break;
    }
    if (have.session) {
      m_phase = Phase::Starting;
      return {.send = Send::Start};
    }
    refuse(nowMs);
    return cancel(Phase::Dropping, Say::NoSession);
  }

  Step fail(const GreetdError& error, std::int64_t nowMs, Have have) noexcept {
    // After a wrong password greetd's worker has already ended, so a cancel fails although the session is gone.
    if (m_phase == Phase::Cancelling) {
      return create(have);
    }
    // A failed create_session leaves no session, so no password could ever be posted: open a new one after a pause
    // (greetd's worker can die with the user session: "unable to send message: ...").
    const bool refusedSession = m_phase == Phase::Creating || m_phase == Phase::Dropping;
    const Say say = error.type == GreetdErrorType::AuthError ? Say::WrongPassword
        : refusedSession                                     ? Say::Retrying
        : m_phase == Phase::Starting                         ? Say::StartFailed
                                                             : Say::CheckFailed;
    if (!refusedSession) {
      return cancel(Phase::Cancelling, say);
    }
    m_phase = Phase::Idle;
    refuse(nowMs);
    return {.send = Send::None, .say = say};
  }

  Phase m_phase = Phase::Idle;
  bool m_submitQueued = false;
  int m_refused = 0;
  std::optional<std::int64_t> m_retryAt;
};
