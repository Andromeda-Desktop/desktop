#pragma once

#include "auth/biometric_activity.h"
#include "auth/fingerprint_auth_machine.h"
#include "core/timer_manager.h"
#include "dbus/name_owner_watch.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class SystemBus;

namespace sdbus {
  class IProxy;
}

class FingerprintAuthenticator {
public:
  using AuthenticatedCallback = std::function<void()>;
  using StatusCallback = std::function<void(const std::string& message, bool isError)>;
  using AvailabilityCallback = std::function<void()>;
  using ActivityCallback = std::function<void(BiometricActivity activity)>;

  explicit FingerprintAuthenticator(SystemBus& bus);
  ~FingerprintAuthenticator();

  FingerprintAuthenticator(const FingerprintAuthenticator&) = delete;
  FingerprintAuthenticator& operator=(const FingerprintAuthenticator&) = delete;

  void setAuthenticatedCallback(AuthenticatedCallback callback);
  void setStatusCallback(StatusCallback callback);
  // Called when available(), lockedOut(), busy() or paused() changes.
  void setAvailabilityCallback(AvailabilityCallback callback) { m_onAvailability = std::move(callback); }
  // Active while a finger is on the sensor; Match or Miss when fprintd judged it.
  void setActivityCallback(ActivityCallback callback) { m_onActivity = std::move(callback); }
  [[nodiscard]] BiometricActivity activity() const noexcept { return m_activity; }
  // A finger is enrolled and the sensor listens now or after the running retry (false until fprintd answers).
  [[nodiscard]] bool available() const noexcept { return m_machine.available(); }
  // Too many misses: off until resetAttempts(), whatever stop(), start(), sleep or fprintd do meanwhile.
  [[nodiscard]] bool lockedOut() const noexcept { return m_machine.lockedOut(); }
  // Another program holds the reader (fprintd refused the Claim as AlreadyInUse): fingerprint waits for wake or the
  // next lock.
  [[nodiscard]] bool busy() const noexcept { return m_busy && m_machine.phase() == fingerprint_auth::Phase::Idle; }
  [[nodiscard]] bool paused() const noexcept { return m_machine.paused(); }

  // Does nothing after too many misses, until resetAttempts().
  void start();
  void stop();
  // A new lock: misses from the previous one no longer keep fingerprint off.
  void resetAttempts();
  // The session goes to sleep (true) or resumes (false).
  void onSleep(bool sleeping);

private:
  void run(fingerprint_auth::Commands commands);
  void runCommands(fingerprint_auth::Commands commands);
  void setActivity(BiometricActivity activity);
  // A finger counts as on the sensor only while a verify runs.
  void settleActivity();
  void notifyAvailability();
  // Asks fprintd for its default device without blocking; on the reply it sets up m_device and claims it.
  void requestDevice(std::uint64_t attempt);
  bool createDeviceProxy(const std::string& path);
  void claimDevice(std::uint64_t attempt);
  void startVerify(std::uint64_t attempt);
  void stopVerify();
  void releaseDevice();
  void handleVerifyStatus(const std::string& result, bool done);
  void handleFingerPresent(bool present);
  void emitStatus(const std::string& message, bool isError);
  void clearStatus();

  SystemBus& m_bus;
  NameOwnerWatch m_fprintOwner;
  std::unique_ptr<sdbus::IProxy> m_device;
  std::unique_ptr<sdbus::IProxy> m_manager; // alive while GetDefaultDevice is pending

  AuthenticatedCallback m_onAuthenticated;
  StatusCallback m_onStatus;

  Timer m_retryTimer;

  fingerprint_auth::Machine m_machine;
  // available(), lockedOut(), busy() and paused() as the callback last reported them; only edge detection.
  unsigned m_reportedState = 0;
  // What this authenticator last put on screen: "Reading fingerprint" (cleared when the finger lifts) or an error
  // (kept through the re-arm after a miss).
  bool m_presentShown = false;
  bool m_errorShown = false;
  bool m_busy = false;
  AvailabilityCallback m_onAvailability;
  ActivityCallback m_onActivity;
  BiometricActivity m_activity = BiometricActivity::Idle;
};
