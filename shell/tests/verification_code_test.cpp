#include "notification/notification.h"
#include "notification/verification_code.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <optional>
#include <string>
#include <string_view>

namespace {

  std::optional<std::string> codeIn(std::string_view summary, std::string_view body) {
    const auto found = findVerificationCode(summary, body);
    return found.has_value() ? std::optional<std::string>(found->code) : std::nullopt;
  }

  void finds(std::string_view summary, std::string_view body, std::string_view expected) {
    const auto code = codeIn(summary, body);
    if (code != std::optional<std::string>(expected)) {
      std::println(stderr, "expected \"{}\" in \"{}\" / \"{}\", got \"{}\"", expected, summary, body, code.value_or("(none)"));
    }
    TEST_CHECK(code == std::optional<std::string>(expected));
  }

  void findsNothing(std::string_view summary, std::string_view body) {
    const auto code = codeIn(summary, body);
    if (code.has_value()) {
      std::println(stderr, "expected no code in \"{}\" / \"{}\", got \"{}\"", summary, body, *code);
    }
    TEST_CHECK(!code.has_value());
  }

  void testSignInCodes() {
    finds("Google", "G-482913 is your Google verification code.", "482913");
    finds("Messages", "Your WhatsApp code: 482-913\nDon't share this code with others", "482913");
    finds("Instagram", "Use 482 913 to verify your Instagram account.", "482913");
    finds("Uber", "Your Uber code: 4821. Never share this code.", "4821");
    finds("Telegram", "Login code: 73921. Do not give this code to anyone, even if they say they are from Telegram!", "73921");
    finds("Microsoft account", "Security code: 9137462", "9137462");
    finds("GitHub", "Verification code: 12345678", "12345678");
    finds("Epic Games", "Your two-factor sign in code\nYour two-factor sign in code is 774310. It expires in 30 minutes.",
          "774310");
    finds("Apple", "Your Apple ID Code is: 552918. Don't share it with anyone.", "552918");
    finds("Steam", "Your Steam Guard code is: FQKJW", "FQKJW");
    finds("Slack", "Your confirmation code is 4KX-9Q2", "4KX-9Q2");
    finds("Bank", "OTP for txn of INR 1,250.00 at AMAZON on card ending 4821 is 662019. Valid for 3 mins.", "662019");
    finds("Bank", "662019 is the OTP for your transaction of Rs 5000. Do not share it with anyone.", "662019");
    finds("SMS", "Your verification code is 482913.Valid for 10 minutes", "482913");
    finds("Discord", "Your Discord login code is 104 223", "104223");
    finds("Login", "Use this code to sign in: AB12CD", "AB12CD");
    finds("Code", "Your one-time passcode is 12 34 56", "123456");
    finds("Zoom", "Meeting ID: 482 913 2201 Passcode: 774310", "774310");
    finds("Amazon", "Your Amazon OTP is 482913. Your order 402-1234567-1234567 will arrive soon", "482913");
    finds("Mail", "Here is the code you need to complete your sign in:\n\n381027\n\nIf you didn't request this, ignore it.",
          "381027");
  }

  void testOtherLanguages() {
    finds("Mensajes", "Tu código de verificación es 482913", "482913");
    finds("Nachrichten", "Ihr Bestätigungscode lautet 482913", "482913");
    finds("Messages", "Votre code de vérification est 482913", "482913");
    finds("Сообщения", "Ваш код подтверждения: 482913", "482913");
    finds("短信", "【某某】您的验证码是482913，5分钟内有效。", "482913");
    finds("メッセージ", "認証コード：482913", "482913");
    finds("메시지", "[Web발신] 인증번호 [482913]를 입력해주세요.", "482913");
    finds("संदेश", "आपका ओटीपी 482913 है।", "482913");
  }

  void testOriginBound() {
    finds("Messages", "747723 is your ExampleCo authentication code.\n\n@example.com #747723", "747723");
    finds("Messages", "Your code is 8810.\n@login.example.com #8810 @example.org", "8810");
  }

  void testSeparatorsInsideCodes() {
    finds("Mail", "Your verification code is 482\u00A0913", "482913");
    finds("Mail", "Your verification code is 48\u206329\u206313", "482913");
  }

  void testNotCodes() {
    findsNothing("Chrome", "#solver\nclaude.ai");
    findsNothing("WhatsApp", "Goonjal: mult ni xa lol");
    findsNothing("Food", "Take a photo of your food or log what you ate before wrapping up your day.");
    findsNothing("Calendar", "Team sync at 1430 in room 4021");
    findsNothing("Shop", "Use code SAVE20 for 20% off your next order");
    findsNothing("Shop", "Your promo code 482913 is waiting");
    findsNothing("Shop", "Order #482913 has shipped. Track it with code 1Z999AA10123456784.");
    findsNothing("Bank", "Rs 4821 debited from a/c XX4821 on 17-12-2026. Avl bal: 12,450.00");
    findsNothing("Phone", "Missed call from +1 555 123 4567, code: unknown");
    findsNothing("Phone", "Call us on 1800 209 4999 for your access code");
    findsNothing("Mail", "Your password was changed on 2026-12-17. If this wasn't you, call 98765 43210.");
    findsNothing("Mail", "Happy new year 2026! Your code of conduct update is here.");
    findsNothing("Travel", "Flight AI 2401 confirmation code XYZ12A, gate 42");
    findsNothing("Error", "Build failed with error code 4021");
    findsNothing("Store", "Your order verification is done. Order number 48291345.");
    findsNothing("Mail", "Your login link: https://example.com/verify/482913");
    findsNothing("Mail", "Sign in as jane.doe4821@example.com to keep going");
    findsNothing("Address", "Ship to 221B Baker St, PIN code 560001");
    findsNothing("Reminder", "Your login streak is 1500 points away from a reward");
    findsNothing("Version", "Update to version 4821 to keep your code safe");
    findsNothing("Covid", "covid19 pin reminder");
    findsNothing("Mail", "Your code is EXPIRED. Request a new one.");
    findsNothing("SMS", "Your verification code expires soon. Reply STOP to 48291 to opt out");
    findsNothing("Mail", "Hi, the code review for PR 4821 is done");
    findsNothing("Mail", "Your code is 2025");
    findsNothing("Mail", "Two-factor authentication enabled for account 48291374");
    findsNothing("Zoom", "Meeting code 482 9131 2201");
  }

  void testNotificationRules() {
    Notification n{};
    n.summary = "Google";
    n.body = "G-482913 is your Google verification code.";
    TEST_CHECK(notificationVerificationCode(n).has_value() && notificationVerificationCode(n)->code == "482913");
    n.hideContent = true;
    TEST_CHECK(!notificationVerificationCode(n).has_value());
    n.hideContent = false;
    n.actions = {"default", "Open", "copy", "Copy \"482913\""};
    TEST_CHECK(!notificationVerificationCode(n).has_value());
  }

} // namespace

TEST_MAIN(verification_code) {
  testSignInCodes();
  testOtherLanguages();
  testOriginBound();
  testSeparatorsInsideCodes();
  testNotCodes();
  testNotificationRules();
  return 0;
}
