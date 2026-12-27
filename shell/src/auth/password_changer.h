#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>

namespace password_change {

  using KeyringChange =
      std::function<bool(std::span<const std::uint8_t> current, std::span<const std::uint8_t> next)>;

  struct Result {
    bool ok = false;
    // passwd rejected the current password.
    bool wrongCurrent = false;
    // The account password changed, but the login keyring kept the old one.
    bool keyringFailed = false;
    // passwd's own reason when it refused the new password ("BAD PASSWORD: it is too short").
    std::string message;
  };

  // Changes the current user's password through setuid passwd on a pty, then runs `changeKeyring` unless PAM already
  // runs pam_gnome_keyring. Blocks for seconds (pam_faillock delays a wrong password; a stalled PAM stack up to
  // 4 prompts x 15 s): never call it on the main thread.
  // Both strings are cleared before it returns.
  [[nodiscard]] Result change(std::string& current, std::string& next, const KeyringChange& changeKeyring);

} // namespace password_change
