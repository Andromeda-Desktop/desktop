#include "shell/lockscreen/lock_prompt_hint.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <string_view>

using lock_prompt::Hint;
using lock_prompt::Input;

namespace {

  // Keys stand in for their text, so each check names the string the screen shows.
  std::string key(std::string_view k) { return std::string(k); }

  Hint column(const Input& in) { return lock_prompt::columnHint(in, key); }

  bool shows(const Hint& hint, const std::string& text, bool error) { return hint.text == text && hint.error == error; }

  Input fingerprintOnly() {
    Input in;
    in.readyText = "Type your password and press Enter.";
    in.fingerprint = true;
    return in;
  }

  Input fingerprintLockedOut() {
    Input in = fingerprintOnly();
    in.fingerprint = false; // a locked-out reader no longer listens
    in.fingerprintLockedOut = true;
    return in;
  }

  void listeningReaderOffersItself() {
    TEST_CHECK(shows(column(fingerprintOnly()), "lockscreen.hint-fingerprint", false));
    Input ready = fingerprintOnly();
    ready.status = ready.readyText;
    TEST_CHECK(shows(column(ready), "lockscreen.hint-fingerprint", false));
  }

  void aMissShowsUntilReplaced() {
    Input in = fingerprintOnly();
    in.status = "Fingerprint did not match";
    in.statusError = true;
    TEST_CHECK(shows(column(in), "Fingerprint did not match", true));
  }

  // The bug from the laptop: after the last miss the line must say to use the password, and keep saying it once the
  // one-off message is gone (typing then clearing, Escape, a wrong password, sleep and wake).
  void lockoutStaysOnScreen() {
    const Input idle = fingerprintLockedOut();
    TEST_CHECK(shows(column(idle), "auth.fingerprint.too-many-attempts", true));

    Input cleared = idle;
    cleared.status = "Password cleared";
    TEST_CHECK(shows(column(cleared), "auth.fingerprint.too-many-attempts", true));

    Input wrong = idle;
    wrong.status = "Wrong password";
    wrong.statusError = true;
    TEST_CHECK(shows(column(wrong), "Wrong password", true));

    Input typing = idle;
    typing.typing = true;
    TEST_CHECK(column(typing).text.empty());
    typing.capsLock = true;
    TEST_CHECK(shows(column(typing), "lockscreen.caps-lock-on", false));

    Input checking = idle;
    checking.authenticating = true;
    TEST_CHECK(column(checking).text.empty());
  }

  // A biometric that still listens is the hint; the one that is off says nothing over it.
  void anotherWayInStillListens() {
    Input in = fingerprintLockedOut();
    in.face = true;
    TEST_CHECK(shows(column(in), "lockscreen.hint-face", false));
    in.faceOnRequest = true;
    TEST_CHECK(shows(column(in), "lockscreen.hint-face-request", false));
  }

  void faceOffStates() {
    Input in;
    in.faceExhausted = true;
    TEST_CHECK(shows(column(in), "auth.face.too-many-attempts", true));
    in.faceExhausted = false;
    in.faceUnavailable = true;
    TEST_CHECK(shows(column(in), "auth.face.unavailable", true));
    in.fingerprintLockedOut = true;
    TEST_CHECK(shows(column(in), "lockscreen.hint-biometrics-off", true));
    in.faceUnavailable = false;
    in.faceExhausted = true;
    TEST_CHECK(shows(column(in), "lockscreen.hint-biometrics-off", true));
  }

  void nothingSetUpSaysNothing() {
    Input in;
    TEST_CHECK(column(in).text.empty());
    TEST_CHECK(lock_prompt::offHint(in, key).text.empty());
  }

  // The login-box styles use offHint directly: it is empty while any biometric listens.
  void offHintOnlyWhenNoneListens() {
    Input in = fingerprintLockedOut();
    TEST_CHECK(shows(lock_prompt::offHint(in, key), "auth.fingerprint.too-many-attempts", true));
    in.face = true;
    TEST_CHECK(lock_prompt::offHint(in, key).text.empty());
  }

  // Another program holds the reader: say so, and that the password is the way in.
  void busyReader() {
    Input in;
    in.readyText = "Type your password and press Enter.";
    in.fingerprintBusy = true;
    TEST_CHECK(shows(column(in), "lockscreen.hint-fingerprint-busy", true));
    in.status = "Password cleared";
    TEST_CHECK(shows(column(in), "lockscreen.hint-fingerprint-busy", true));
    in.face = true;
    TEST_CHECK(shows(column(in), "Password cleared", false));
  }

  // A reader that keeps failing still comes back, so its line replaces the sensor hint, in the quiet colour.
  void pausedReader() {
    Input in = fingerprintOnly();
    in.fingerprintPaused = true;
    TEST_CHECK(shows(column(in), "lockscreen.hint-fingerprint-paused", false));
    in.face = true;
    TEST_CHECK(shows(column(in), "lockscreen.hint-face-fingerprint", false));
  }

  // The field names what the stack asks for; the line carries only what the stack said, never a way in that rests.
  void promptOfTheStack() {
    Input in = fingerprintLockedOut();
    in.prompting = true;
    TEST_CHECK(column(in).text.empty());
    in.status = "Code sent to your phone";
    TEST_CHECK(shows(column(in), "Code sent to your phone", false));
    in.statusError = true;
    TEST_CHECK(shows(column(in), "Code sent to your phone", true));
    in.typing = true;
    in.status.clear();
    in.statusError = false;
    in.capsLock = true;
    TEST_CHECK(shows(column(in), "lockscreen.caps-lock-on", false));
  }

  // PAM's notice on a refused password (an account locked after too many tries) stays while typing and over the
  // biometric lines; only a newer error replaces it.
  void accountNoticeSurvivesTyping() {
    Input in = fingerprintLockedOut();
    in.accountNotice = "The account is locked due to 3 failed logins.";
    TEST_CHECK(shows(column(in), in.accountNotice, true));
    in.typing = true;
    TEST_CHECK(shows(column(in), in.accountNotice, true));
    in.capsLock = true;
    TEST_CHECK(shows(column(in), in.accountNotice, true));
    in.typing = false;
    in.status = "Can't check your password: failure";
    in.statusError = true;
    TEST_CHECK(shows(column(in), in.status, true));
    in.status.clear();
    in.statusError = false;
    in.authenticating = true;
    TEST_CHECK(column(in).text.empty());
  }

  // Face and fingerprint off until a password (PasswordRequirement): with no card above the account, the line under
  // the field is the only place that says why, so every reason has one there.
  void passwordRequiredSaysWhy() {
    using lock_prompt::PasswordReason;
    Input none; // both readers set up, both kept off by the requirement
    none.readyText = "Type your password and press Enter.";

    // The photo from the laptop: three fingerprint misses. The reader's own line, said once.
    Input fingers = fingerprintLockedOut();
    fingers.passwordReason = PasswordReason::Attempts;
    TEST_CHECK(shows(column(fingers), "auth.fingerprint.too-many-attempts", true));

    // Three wrong passwords or three face misses: no reader line of its own, the reason says it.
    Input attempts = none;
    attempts.passwordReason = PasswordReason::Attempts;
    TEST_CHECK(shows(column(attempts), "lockscreen.hint-password-attempts", true));
    Input faces = attempts;
    faces.faceExhausted = true;
    TEST_CHECK(shows(column(faces), "auth.face.too-many-attempts", true));
    Input both = fingers;
    both.faceExhausted = true;
    TEST_CHECK(shows(column(both), "lockscreen.hint-biometrics-off", true));

    Input age = none;
    age.passwordReason = PasswordReason::Age;
    TEST_CHECK(shows(column(age), "lockscreen.hint-password-age", false));

    // A lock down is the reason, even when a reader also ran out of tries.
    Input down = fingers;
    down.passwordReason = PasswordReason::LockDown;
    TEST_CHECK(shows(column(down), "lockscreen.hint-lock-down", true));

    // It stays after "Password cleared", gives way to a wrong password, and typing hides it, as the reader lines do.
    Input cleared = attempts;
    cleared.status = "Password cleared";
    TEST_CHECK(shows(column(cleared), "lockscreen.hint-password-attempts", true));
    Input wrong = attempts;
    wrong.status = "Wrong password";
    wrong.statusError = true;
    TEST_CHECK(shows(column(wrong), "Wrong password", true));
    Input typing = attempts;
    typing.typing = true;
    TEST_CHECK(column(typing).text.empty());

    // The other login boxes use offHint for the same line.
    TEST_CHECK(shows(lock_prompt::offHint(attempts, key), "lockscreen.hint-password-attempts", true));
    TEST_CHECK(shows(lock_prompt::offHint(down, key), "lockscreen.hint-lock-down", true));
  }

  // A key gesture changes how the password is typed, so it is told beside the other lines; only an error status and
  // the check itself hide it.
  void keyGestureIsToldBesideTheRest() {
    Input in;
    in.readyText = "Type your password and press Enter.";
    in.keyNotice = "Slow Keys On";
    TEST_CHECK(shows(column(in), "Slow Keys On", false));
    in.capsLock = true;
    TEST_CHECK(shows(column(in), "lockscreen.caps-lock-on · Slow Keys On", false));
    in.typing = true;
    TEST_CHECK(shows(column(in), "lockscreen.caps-lock-on · Slow Keys On", false));
    in.capsLock = false;
    TEST_CHECK(shows(column(in), "Slow Keys On", false));

    Input off = fingerprintLockedOut();
    off.keyNotice = in.keyNotice;
    TEST_CHECK(shows(column(off), "auth.fingerprint.too-many-attempts · Slow Keys On", true));
    off.status = "Wrong password";
    off.statusError = true;
    TEST_CHECK(shows(column(off), "Wrong password", true));
    off.authenticating = true;
    TEST_CHECK(column(off).text.empty());
  }

} // namespace

TEST_MAIN(lock_prompt_hint) {
  listeningReaderOffersItself();
  aMissShowsUntilReplaced();
  lockoutStaysOnScreen();
  anotherWayInStillListens();
  faceOffStates();
  nothingSetUpSaysNothing();
  offHintOnlyWhenNoneListens();
  busyReader();
  pausedReader();
  promptOfTheStack();
  accountNoticeSurvivesTyping();
  passwordRequiredSaysWhy();
  keyGestureIsToldBesideTheRest();
  return 0;
}
