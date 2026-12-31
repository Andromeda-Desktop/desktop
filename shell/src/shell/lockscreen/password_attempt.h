#pragma once

#include "auth/pam_prompt_channel.h"
#include "core/latest_request.h"
#include "security/secure_buffer.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

// The password check of the lock screen. PAM runs on a worker and may ask again (a second factor, a new password); what
// it sends for an attempt that was dropped or replaced changes nothing and leaves its worker no prompt to wait on.
class PasswordAttempt {
public:
  enum class Phase : std::uint8_t {
    Idle,
    Checking, // the worker runs
    Asked,    // the worker waits for an answer
  };

  PasswordAttempt() = default;
  PasswordAttempt(const PasswordAttempt&) = delete;
  PasswordAttempt& operator=(const PasswordAttempt&) = delete;
  ~PasswordAttempt() { drop(); }

  [[nodiscard]] Phase phase() const noexcept { return m_phase; }
  [[nodiscard]] bool idle() const noexcept { return m_phase == Phase::Idle; }
  [[nodiscard]] bool checking() const noexcept { return m_phase == Phase::Checking; }
  [[nodiscard]] bool asked() const noexcept { return m_phase == Phase::Asked; }
  // PAM's question, while asked.
  [[nodiscard]] const std::string& question() const noexcept { return m_question; }

  // A new check; the one before it is dropped.
  [[nodiscard]] LatestRequest::Ticket begin() {
    drop();
    m_phase = Phase::Checking;
    return m_request.begin();
  }

  // The worker of `ticket` asks. False when nobody will answer; its channel is cancelled then.
  bool ask(LatestRequest::Ticket ticket, std::string question, std::shared_ptr<PamPromptChannel> channel) {
    if (!m_request.current(ticket)) {
      channel->cancel();
      return false;
    }
    m_phase = Phase::Asked;
    m_question = std::move(question);
    m_channel = std::move(channel);
    return true;
  }

  void answer(security::SecureBuffer answer) {
    if (m_phase != Phase::Asked) {
      return;
    }
    std::exchange(m_channel, nullptr)->answer(std::move(answer));
    m_question.clear();
    m_phase = Phase::Checking;
  }

  // The user does not answer: the question stays until the check ends with a cancelled result.
  void refuse() {
    if (m_phase == Phase::Asked) {
      m_channel->cancel();
    }
  }

  // The result of `ticket`. False when it is no longer the attempt that runs.
  [[nodiscard]] bool finish(LatestRequest::Ticket ticket) {
    if (!m_request.current(ticket)) {
      return false;
    }
    drop();
    return true;
  }

  // Nothing the worker still sends applies.
  void drop() {
    m_request.cancel();
    if (m_channel != nullptr) {
      std::exchange(m_channel, nullptr)->cancel();
    }
    m_question.clear();
    m_phase = Phase::Idle;
  }

private:
  Phase m_phase = Phase::Idle;
  LatestRequest m_request;
  std::string m_question;
  std::shared_ptr<PamPromptChannel> m_channel;
};
