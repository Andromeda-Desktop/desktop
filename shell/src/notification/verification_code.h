#pragma once

#include <optional>
#include <string>
#include <string_view>

struct Notification;

// A one-time code (sign-in, 2FA, OTP) found in a notification's text, for its Copy action. Detection is local and
// precision-first: a code-shaped token counts only next to a code word ("code", "OTP", "verification", "验证码" ...),
// and phone numbers, amounts, dates, years, card endings and order or reference numbers are left alone.
// The code is never logged or stored by this module.
struct VerificationCode {
  std::string code; // what Copy puts on the clipboard: digit groups joined ("123 456" -> "123456")
};

[[nodiscard]] std::optional<VerificationCode> findVerificationCode(std::string_view summary, std::string_view body);

// The code a notification's Copy action copies: none while its content is hidden (a shared screen), or when the app
// already offers a copy action of its own (Google Messages' "Copy 123456").
[[nodiscard]] std::optional<VerificationCode> notificationVerificationCode(const Notification& notification);

// The action key of that Copy action on banners and notification center cards; never sent to the app.
inline constexpr std::string_view kCopyCodeAction = "x-andromeda-copy-code";
