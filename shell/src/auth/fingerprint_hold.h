#pragma once

#include <memory>
#include <string>
#include <vector>

namespace sdbus {
  class IConnection;
  class IProxy;
} // namespace sdbus

// Keeps the user's fingerprint readers claimed while the PAM stack checks a typed password. pam_fprintd then gives up
// at once instead of waiting up to 10 s for a finger, and a finger cannot pass for the password. Blocks: only for the
// PAM helper process, which has no loop.
class FingerprintHold {
public:
  // Claims nothing unless `service` runs pam_fprintd and can go on without it (pam_fingerprint.h).
  explicit FingerprintHold(const std::string& service);
  // Releases them, so the lock screen finds them free when it listens again.
  ~FingerprintHold();

  FingerprintHold(const FingerprintHold&) = delete;
  FingerprintHold& operator=(const FingerprintHold&) = delete;

private:
  std::unique_ptr<sdbus::IConnection> m_bus;
  std::vector<std::unique_ptr<sdbus::IProxy>> m_claimed;
};
