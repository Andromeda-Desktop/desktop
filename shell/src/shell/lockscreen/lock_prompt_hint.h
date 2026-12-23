#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

// The line under the lock screen's password field, worked out from the lock state alone so a test can check what the
// screen says in each state. A biometric that is off for the rest of the lock (too many misses, the camera gone) is a
// state, not an event: its line comes back whenever nothing else is shown, after typing is cleared, a wrong password,
// or the screen sleeping and waking.
namespace lock_prompt {

  using Translate = std::function<std::string(std::string_view key)>;

  struct Input {
    // The lock screen's own status line (a result, a biometric message), and whether it is an error.
    std::string status;
    bool statusError = false;
    // The status text that means "nothing to say" (lockscreen.ready, translated).
    std::string readyText;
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
  };

  struct Hint {
    std::string text;
    bool error = false;
  };

  // A biometric is off and none is left to listen: the password is the only way in, and the line says so. Empty
  // while another biometric still listens (its own hint names it) or nothing was ever set up.
  inline Hint offHint(const Input& in, const Translate& tr) {
    if (in.face || in.fingerprint) {
      return {};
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
    if (in.faceUnavailable) {
      return {tr("auth.face.unavailable"), true};
    }
    if (in.fingerprintBusy) {
      return {tr("lockscreen.hint-fingerprint-busy"), true};
    }
    return {};
  }

  inline constexpr std::size_t kForgotAfter = 3;

  // The line after a refused password. From the kForgotAfter-th one in this lock it says what to do about a forgotten
  // password; until then it offers the sensor, if that listens.
  inline const char* wrongPasswordKey(std::size_t rejected, bool sensor) {
    return rejected >= kForgotAfter ? "lockscreen.wrong-password-forgot"
        : sensor                    ? "lockscreen.wrong-password-or-sensor"
                                    : "lockscreen.wrong-password";
  }

  // The column's hint: checking shows nothing; an error status shows as it is (a wrong password); then the system's
  // notice about the account, also while typing; then a biometric that is off, over any other status ("Password
  // cleared"); then the status; then the ways in that listen. Typing hides the biometric lines, and Caps Lock shows
  // over a typed password.
  inline Hint columnHint(const Input& in, const Translate& tr) {
    if (in.authenticating) {
      return {};
    }
    Hint hint;
    const bool ready = in.status.empty() || in.status == in.readyText;
    if (!ready && in.statusError) {
      hint = {in.status, true};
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
    if (!hint.error && in.typing && in.capsLock) {
      hint = {tr("lockscreen.caps-lock-on"), false};
    }
    return hint;
  }

} // namespace lock_prompt
