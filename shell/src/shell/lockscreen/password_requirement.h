#pragma once

#include <array>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// When the lock screen takes the password only: face and fingerprint stay off until a password unlock. Unlike the miss
// counts, a requirement outlives its lock and the lock process, so an unlock by other means does not clear it.
class PasswordRequirement {
public:
  // Ordered by strength. Phone comes from the running lock (LockLifecycle::Relock::Phone) and is never stored here.
  enum class Reason : std::uint8_t { None, Age, Attempts, LockDown, Phone };

  static constexpr std::int64_t kMaxAgeMillis = std::int64_t{72} * 60 * 60 * 1000;

  // Times are CLOCK_BOOTTIME milliseconds: they count a suspend, and the clock cannot be set back.
  // A session without a password unlock yet counts from its start.
  void sessionStarted(std::int64_t now) noexcept { passwordAccepted(now); }

  void passwordAccepted(std::int64_t now) noexcept {
    m_reason = Reason::None;
    m_passwordAt = now;
  }

  // Attempts or LockDown; the stronger one stays.
  void require(Reason reason) noexcept {
    if (reason > m_reason && reason < Reason::Phone) {
      m_reason = reason;
    }
  }

  [[nodiscard]] Reason reason(std::int64_t now) const noexcept {
    if (m_reason != Reason::None) {
      return m_reason;
    }
    // A time ahead of the clock is not from this boot: nothing says when the password was typed.
    return now < m_passwordAt || now - m_passwordAt >= kMaxAgeMillis ? Reason::Age : Reason::None;
  }

  // Until face and fingerprint stop for their age; 0 when a password is required already.
  [[nodiscard]] std::int64_t remainingMillis(std::int64_t now) const noexcept {
    return reason(now) == Reason::None ? kMaxAgeMillis - (now - m_passwordAt) : 0;
  }

  // "<reason> <time>"
  [[nodiscard]] std::string serialize() const {
    return std::string(kNames[static_cast<std::size_t>(m_reason)]) + ' ' + std::to_string(m_passwordAt) + '\n';
  }

  // Unreadable text requires the password.
  [[nodiscard]] static PasswordRequirement parse(std::string_view text) {
    PasswordRequirement parsed;
    parsed.m_reason = Reason::Age;
    if (text.ends_with('\n')) {
      text.remove_suffix(1);
    }
    const auto space = text.find(' ');
    if (space == std::string_view::npos) {
      return parsed;
    }
    const std::string_view time = text.substr(space + 1);
    std::int64_t at = 0;
    const auto [end, error] = std::from_chars(time.data(), time.data() + time.size(), at);
    if (error != std::errc{} || end != time.data() + time.size() || at < 0) {
      return parsed;
    }
    for (std::size_t i = 0; i < kNames.size(); ++i) {
      if (text.substr(0, space) == kNames[i]) {
        parsed.m_reason = static_cast<Reason>(i);
        parsed.m_passwordAt = at;
      }
    }
    return parsed;
  }

  bool operator==(const PasswordRequirement&) const = default;

private:
  static constexpr std::array<std::string_view, 4> kNames{"none", "age", "attempts", "lockdown"};

  Reason m_reason = Reason::None;
  std::int64_t m_passwordAt = 0;
};
