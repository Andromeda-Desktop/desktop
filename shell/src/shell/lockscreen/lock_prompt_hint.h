#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <utility>

// The line under the lock screen's password field, worked out from the lock state alone so a test can check what the
// screen says in each state. A biometric that is off for the rest of the lock (too many misses, the camera gone) is a
// state, not an event: its line comes back whenever nothing else is shown, after typing is cleared, a wrong password,
// or the screen sleeping and waking.
namespace lock_prompt {

  using Translate = std::function<std::string(std::string_view key)>;

  // Why face and fingerprint stay off until a password unlock (PasswordRequirement), for the line under the field.
  // A lock from the phone has its own card above the account, so it has no line here.
  enum class PasswordReason { None, Attempts, Age, LockDown };

  struct Input {
    // The lock screen's own status line (a result, a biometric message), and whether it is an error.
    std::string status;
    bool statusError = false;
    // The status text that means "nothing to say" (lockscreen.ready, translated).
    std::string readyText;
    // The PAM stack asks for something else than the password (a one-time code); the field names it.
    bool prompting = false;
    bool typing = false;
    bool authenticating = false;
    bool capsLock = false;
    // Ways in that still listen.
    bool face = false;
    bool faceOnRequest = false;
    bool fingerprint = false;
    // Ways in that are off until the next lock.
    bool faceExhausted = false;
    bool faceUnavailable = false;
    bool fingerprintLockedOut = false;
    // Another program holds the reader, so fingerprint is off until wake or the next lock.
    bool fingerprintBusy = false;
    // The reader keeps failing and retries by itself: a touch may do nothing for up to a minute.
    bool fingerprintPaused = false;
    // What the system said when it refused the last password (an account locked after too many tries, from PAM).
    // Kept until the next attempt, so typing does not hide it.
    std::string accountNotice;
    // Face and fingerprint are off until a password unlock, and why.
    PasswordReason passwordReason = PasswordReason::None;
    // What a key gesture turned on or off during this lock, such as "Slow Keys On"; empty for none.
    std::string keyNotice;
  };

  struct Hint {
    std::string text;
    bool error = false;
  };

  // `text` with the notice of a key gesture after it.
  inline std::string withKeyNotice(std::string text, const std::string& notice) {
    if (notice.empty()) {
      return text;
    }
    return text.empty() ? notice : std::move(text) + " · " + notice;
  }

  // A biometric is off and none is left to listen: the password is the only way in, and the line says so. Empty
  // while another biometric still listens (its own hint names it) or nothing was ever set up.
  inline Hint offHint(const Input& in, const Translate& tr) {
    if (in.face || in.fingerprint) {
      return {};
    }
    // A lock down is why every reader is off, whatever else happened to one of them.
    if (in.passwordReason == PasswordReason::LockDown) {
      return {tr("lockscreen.hint-lock-down"), true};
    }
    const bool faceOff = in.faceExhausted || in.faceUnavailable;
    if (in.fingerprintLockedOut && faceOff) {
      return {tr("lockscreen.hint-biometrics-off"), true};
    }
    if (in.fingerprintLockedOut) {
      return {tr("auth.fingerprint.too-many-attempts"), true};
    }
    if (in.faceExhausted) {
      return {tr("auth.face.too-many-attempts"), true};
    }
    // Too many tries overall (wrong passwords, or misses of the other reader), or 3 days without a password.
    if (in.passwordReason == PasswordReason::Attempts) {
      return {tr("lockscreen.hint-password-attempts"), true};
    }
    if (in.passwordReason == PasswordReason::Age) {
      return {tr("lockscreen.hint-password-age"), false};
    }
    if (in.faceUnavailable) {
      return {tr("auth.face.unavailable"), true};
    }
    if (in.fingerprintBusy) {
      return {tr("lockscreen.hint-fingerprint-busy"), true};
    }
    return {};
  }

  // The column's hint: checking shows nothing; an error status shows as it is (a wrong password); then the system's
  // notice about the account, also while typing; then a biometric that is off, over any other status ("Password
  // cleared"); then the status; then the ways in that listen. Typing hides the biometric lines, and Caps Lock shows
  // over a typed password. A prompt of the stack shows only what the stack said with it. A key gesture is told after
  // any of these but an error status, also with nothing typed, where Caps Lock then shows too.
  inline Hint columnHint(const Input& in, const Translate& tr) {
    if (in.authenticating) {
      return {};
    }
    Hint hint;
    const bool ready = in.status.empty() || in.status == in.readyText;
    if (!ready && (in.statusError || in.prompting)) {
      hint = {in.status, in.statusError};
    } else if (in.prompting) {
      // No other way in counts now: the readers rest until the check ends.
    } else if (!in.accountNotice.empty()) {
      hint = {in.accountNotice, true};
    } else if (const Hint off = in.typing ? Hint{} : offHint(in, tr); !off.text.empty()) {
      hint = off;
    } else if (!ready) {
      hint = {in.status, in.statusError};
    } else if (!in.typing) {
      const char* method = in.face && in.fingerprint ? "lockscreen.hint-face-fingerprint"
          : in.face                                  ? (in.faceOnRequest ? "lockscreen.hint-face-request" : "lockscreen.hint-face")
          : in.fingerprint                           ? (in.fingerprintPaused ? "lockscreen.hint-fingerprint-paused" : "lockscreen.hint-fingerprint")
                                                     : nullptr;
      if (method != nullptr) {
        hint = {tr(method), false};
      }
    }
    if (!hint.error && in.capsLock && (in.typing || !in.keyNotice.empty())) {
      hint = {tr("lockscreen.caps-lock-on"), false};
    }
    if (ready || !in.statusError) {
      hint.text = withKeyNotice(std::move(hint.text), in.keyNotice);
    }
    return hint;
  }

} // namespace lock_prompt
