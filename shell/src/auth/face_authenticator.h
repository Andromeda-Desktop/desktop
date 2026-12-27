#pragma once

#include "auth/biometric_activity.h"
#include "auth/face_auth_machine.h"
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

// Hands-free face unlock through gazed (com.gundulabs.Gaze). gazed owns the camera and decides the match; this class
// claims it for the current user, runs one verify at a time, and reports progress. See docs/face.md.
class FaceAuthenticator {
public:
  using AuthenticatedCallback = std::function<void()>;
  using StatusCallback = std::function<void(const std::string& message, bool isError)>;
  using AvailabilityCallback = std::function<void()>;
  using ActivityCallback = std::function<void(BiometricActivity activity)>;

  FaceAuthenticator(SystemBus& bus, std::string user);
  ~FaceAuthenticator();

  FaceAuthenticator(const FaceAuthenticator&) = delete;
  FaceAuthenticator& operator=(const FaceAuthenticator&) = delete;

  void setAuthenticatedCallback(AuthenticatedCallback callback);
  void setStatusCallback(StatusCallback callback);
  void setAvailabilityCallback(AvailabilityCallback callback) { m_onAvailability = std::move(callback); }
  // Active while the camera looks for a face; Match or Miss when a verify judged one.
  void setActivityCallback(ActivityCallback callback) { m_onActivity = std::move(callback); }
  [[nodiscard]] BiometricActivity activity() const noexcept { return m_activity; }
  // Asks gazed whether the user has a face enrolled; the camera stays off.
  void probe();
  // gazed runs and the user has a face enrolled (false until a probe or a scan answers).
  [[nodiscard]] bool available() const noexcept { return m_machine.enrolled(); }
  // Off until resetAttempts(): too many misses, or the camera could not be used.
  [[nodiscard]] bool exhausted() const noexcept { return m_machine.phase() == face_auth::Phase::Exhausted; }
  [[nodiscard]] bool unavailable() const noexcept { return m_machine.phase() == face_auth::Phase::Unavailable; }

  // Neither clears the misses: start() also tries a camera again that could not be used, resume() (after a wrong
  // password) does not.
  void start();
  void resume();
  void stop();
  // The session goes to sleep (true) or resumes (false).
  void onSleep(bool sleeping);
  // A key press or pointer button: retries a verify that ended without judging a face.
  void onUserActivity();
  // On request (lockscreen.face_on_request): the camera runs only after request(), one scan per request, and a
  // scan that ends without a match waits for the next request instead of retrying.
  void setOnRequest(bool onRequest) { m_onRequest = onRequest; }
  [[nodiscard]] bool onRequest() const noexcept { return m_onRequest; }
  // Starts a new lock: clears the miss count and the unavailable state.
  void resetAttempts() noexcept { m_machine.resetAttempts(); }
  void request();

private:
  bool ensureProxy();
  // Sends the calls a machine transition asked for and keeps the retry timer in step with the phase.
  void run(face_auth::Commands commands);
  void runCommands(face_auth::Commands commands);
  void setActivity(BiometricActivity activity);
  // A scan that is no longer running rests: stop, sleep, a lost daemon or a failed call ends Active.
  void settleActivity();
  void callAsync(const char* method, std::uint64_t attempt);
  void handleFaceStatus(const std::string& status);
  void handleVerifyStatus(const std::string& result, bool judged, const std::string& rgb, const std::string& ir);
  void handleDaemonGone();
  void emitStatus(const std::string& message, bool isError);
  void notifyIfAvailabilityChanged(bool wasAvailable);

  SystemBus& m_bus;
  std::string m_user;
  std::unique_ptr<sdbus::IProxy> m_gaze;
  NameOwnerWatch m_gazeOwner;

  AuthenticatedCallback m_onAuthenticated;
  StatusCallback m_onStatus;
  AvailabilityCallback m_onAvailability;
  ActivityCallback m_onActivity;
  BiometricActivity m_activity = BiometricActivity::Idle;

  Timer m_retryTimer;

  face_auth::Machine m_machine;
  bool m_onRequest = false;
};
