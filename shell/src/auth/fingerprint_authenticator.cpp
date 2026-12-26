#include "auth/fingerprint_authenticator.h"

#include "core/log.h"
#include "dbus/system_bus.h"
#include "i18n/i18n.h"
#include "dbus/reply_log.h"

#include <chrono>
#include <map>
#include <optional>
#include <sdbus-c++/Error.h>
#include <sdbus-c++/IConnection.h>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <string>
#include <utility>

namespace {
  constexpr Logger kLog("fingerprint");

  const sdbus::ServiceName kFprintBusName{"net.reactivated.Fprint"};
  const sdbus::ObjectPath kManagerPath{"/net/reactivated/Fprint/Manager"};
  constexpr auto kManagerInterface = "net.reactivated.Fprint.Manager";
  constexpr auto kDeviceInterface = "net.reactivated.Fprint.Device";
  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";


  constexpr auto kRetryDelay = std::chrono::milliseconds(250);

  enum class MatchResult {
    Invalid,
    NoMatch,
    Matched,
    Retry,
    SwipeTooShort,
    FingerNotCentered,
    RemoveAndRetry,
    Disconnected,
    UnknownError,
  };

  MatchResult parseVerifyResult(const std::string& result) {
    static const std::map<std::string, MatchResult> kResults = {
        {"verify-no-match", MatchResult::NoMatch},
        {"verify-match", MatchResult::Matched},
        {"verify-retry-scan", MatchResult::Retry},
        {"verify-swipe-too-short", MatchResult::SwipeTooShort},
        {"verify-finger-not-centered", MatchResult::FingerNotCentered},
        {"verify-remove-and-retry", MatchResult::RemoveAndRetry},
        {"verify-disconnected", MatchResult::Disconnected},
        {"verify-unknown-error", MatchResult::UnknownError},
    };
    const auto it = kResults.find(result);
    return it == kResults.end() ? MatchResult::Invalid : it->second;
  }

  const sdbus::Error::Name kAlreadyInUse{"net.reactivated.Fprint.Error.AlreadyInUse"};

  fingerprint_auth::Reply replyOf(const std::optional<sdbus::Error>& error) {
    using fingerprint_auth::Reply;
    if (!error.has_value()) {
      return Reply::Ok;
    }
    const auto& name = error->getName();
    // Suspend/resume can drop the claim while the proxy survives.
    if (name == sdbus::Error::Name{"net.reactivated.Fprint.Error.ClaimDevice"}) {
      return Reply::ClaimLost;
    }
    // A reader that comes back after a sleep gets a new device object, and the old one is gone.
    if (name == kAlreadyInUse
        || name == sdbus::Error::Name{"org.freedesktop.DBus.Error.UnknownObject"}
        || name == sdbus::Error::Name{"org.freedesktop.DBus.Error.UnknownMethod"}) {
      return Reply::Transient;
    }
    return Reply::Failed;
  }
} // namespace

using fingerprint_auth::Phase;

FingerprintAuthenticator::FingerprintAuthenticator(SystemBus& bus) : m_bus(bus) {
  m_fprintOwner = NameOwnerWatch::changes(
      m_bus.connection(), kFprintBusName,
      [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& /*newOwner*/) {
        if (oldOwner.empty()) {
          return;
        }
        kLog.info("fprintd left the bus; claiming the fingerprint device again");
        m_device.reset();
        run(m_machine.serviceLost());
      }
  );
}

FingerprintAuthenticator::~FingerprintAuthenticator() { stop(); }

void FingerprintAuthenticator::setAuthenticatedCallback(AuthenticatedCallback callback) {
  m_onAuthenticated = std::move(callback);
}

void FingerprintAuthenticator::setStatusCallback(StatusCallback callback) { m_onStatus = std::move(callback); }

void FingerprintAuthenticator::start() {
  if (!m_machine.active()) {
    m_busy = false;
  }
  m_errorShown = false;
  m_presentShown = false;
  if (!m_machine.active()) {
    m_activity = BiometricActivity::Idle;
  }
  run(m_machine.start());
}

void FingerprintAuthenticator::resetAttempts() { m_machine.resetAttempts(); }

// Release even after verify-disconnected: fprintd also reports libfprint's recoverable TOO_HOT
// cutoff that way and keeps our claim until Release or until this long-lived connection closes.
void FingerprintAuthenticator::stop() { run(m_machine.stop()); }

void FingerprintAuthenticator::run(fingerprint_auth::Commands commands) {
  runCommands(commands);
  settleActivity();
}

void FingerprintAuthenticator::runCommands(fingerprint_auth::Commands commands) {
  const std::uint64_t attempt = m_machine.attempt();
  if ((commands & fingerprint_auth::VerifyStop) != 0) {
    callStop("VerifyStop");
  }
  if ((commands & fingerprint_auth::Release) != 0) {
    callStop("Release");
    kLog.info("releasing fingerprint device");
  }
  if ((commands & fingerprint_auth::RequestDevice) != 0) {
    requestDevice(attempt);
  }
  if ((commands & fingerprint_auth::Claim) != 0) {
    claimDevice(attempt);
  }
  if ((commands & fingerprint_auth::VerifyStart) != 0) {
    startVerify(attempt);
  }
  const Phase phase = m_machine.phase();
  if (phase != Phase::RetryWait && phase != Phase::ReclaimWait && phase != Phase::Cooldown) {
    m_retryTimer.stop();
  } else if (!m_retryTimer.active()) {
    const auto delay = phase == Phase::Cooldown ? m_machine.cooldownDelay() : kRetryDelay;
    m_retryTimer.start(delay, [this] { run(m_machine.retryDue()); });
  }
  notifyAvailability();
}

// Async: GetDefaultDevice D-Bus-activates fprintd, which can take seconds; the lock screen must not wait for it.
void FingerprintAuthenticator::requestDevice(std::uint64_t attempt) {
  try {
    m_manager = sdbus::createProxy(m_bus.connection(), kFprintBusName, kManagerPath);
    m_manager->callMethodAsync("GetDefaultDevice")
        .onInterface(kManagerInterface)
        .uponReplyInvoke([this, attempt](std::optional<sdbus::Error> e, sdbus::ObjectPath path) {
          if (!m_machine.current(attempt, Phase::RequestingDevice)) {
            return;
          }
          if (e.has_value()) {
            kLog.info("no fprintd device available: {}", e->what());
            m_busy = false;
          }
          const bool ok = !e.has_value() && createDeviceProxy(path);
          run(m_machine.deviceReply(attempt, ok));
        });
  } catch (const sdbus::Error& e) {
    kLog.info("no fprintd device available: {}", e.what());
    m_machine.callFailed(attempt);
    notifyAvailability();
  }
}

bool FingerprintAuthenticator::createDeviceProxy(const std::string& path) {
  kLog.info("using fingerprint device {}", path.c_str());
  try {
    m_device = sdbus::createProxy(m_bus.connection(), kFprintBusName, sdbus::ObjectPath(path));
  } catch (const sdbus::Error& e) {
    kLog.warn("could not create device proxy: {}", e.what());
    m_device.reset();
    return false;
  }

  m_device->uponSignal("VerifyStatus").onInterface(kDeviceInterface).call([this](const std::string& result, bool done) {
    if (!m_bus.isNameOwner(kFprintBusName, m_device->getCurrentlyProcessedMessage().getSender())) {
      kLog.warn("ignoring VerifyStatus signal not sent by fprintd");
      return;
    }
    handleVerifyStatus(result, done);
  });

  m_device->uponSignal("PropertiesChanged")
      .onInterface(kPropertiesInterface)
      .call([this](
                const std::string& interfaceName, const std::map<std::string, sdbus::Variant>& changed,
                const std::vector<std::string>& /*invalidated*/
            ) {
        if (interfaceName != kDeviceInterface) {
          return;
        }
        if (!m_bus.isNameOwner(kFprintBusName, m_device->getCurrentlyProcessedMessage().getSender())) {
          return;
        }
        const auto it = changed.find("finger-present");
        if (it == changed.end()) {
          return;
        }
        try {
          handleFingerPresent(it->second.get<bool>());
        } catch (const sdbus::Error&) {
        }
      });

  return true;
}

void FingerprintAuthenticator::claimDevice(std::uint64_t attempt) {
  try {
    m_device->callMethodAsync("Claim")
        .onInterface(kDeviceInterface)
        .withArguments(std::string{})
        .uponReplyInvoke([this](std::optional<sdbus::Error> e) {
          if (e.has_value()) {
            kLog.info("could not claim fingerprint device: {}", e->what());
          } else {
            kLog.info("claimed fingerprint device");
          }
          m_busy = e.has_value() && e->getName() == kAlreadyInUse;
          run(m_machine.claimReply(replyOf(e)));
        });
  } catch (const sdbus::Error& e) {
    kLog.info("could not claim fingerprint device: {}", e.what());
    m_machine.callFailed(attempt);
    notifyAvailability();
  }
}

void FingerprintAuthenticator::startVerify(std::uint64_t attempt) {
  try {
    m_device->callMethodAsync("VerifyStart")
        .onInterface(kDeviceInterface)
        .withArguments(std::string{"any"})
        .uponReplyInvoke([this, attempt](std::optional<sdbus::Error> e) {
          if (!m_machine.current(attempt, Phase::StartingVerify)) {
            return;
          }
          if (e.has_value()) {
            kLog.info("could not start fingerprint verification: {}", e->what());
          }
          run(m_machine.verifyStartReply(attempt, replyOf(e)));
          if (m_machine.phase() == Phase::Verifying) {
            kLog.debug("fingerprint verification started");
            // The prompt already says to touch the sensor. A miss stays on screen through the re-arm that follows it.
            if (!m_errorShown) {
              clearStatus();
            }
          } else if (m_machine.phase() == Phase::Idle) {
            clearStatus(); // issue loading: drop the status message
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.info("could not start fingerprint verification: {}", e.what());
    m_machine.callFailed(attempt);
    notifyAvailability();
  }
}

void FingerprintAuthenticator::notifyAvailability() {
  // Each of these changes what the lock screen says under the field.
  const unsigned state = (available() ? 1U : 0U) | (lockedOut() ? 2U : 0U) | (busy() ? 4U : 0U) | (paused() ? 8U : 0U);
  if (state == m_reportedState) {
    return;
  }
  m_reportedState = state;
  if (m_onAvailability) {
    m_onAvailability();
  }
}

// The machine waits for the answer before the next attempt; an error is one too. Async: fprintd can take seconds while
// the sensor is busy, and the lock screen must not wait for it. The proxy stays until the next device reply replaces
// it: this can run inside one of its own reply handlers.
void FingerprintAuthenticator::callStop(const char* method) {
  const std::uint64_t service = m_machine.service();
  if (m_device == nullptr) {
    run(m_machine.settled(service));
    return;
  }
  try {
    m_device->callMethodAsync(method)
        .onInterface(kDeviceInterface)
        .uponReplyInvoke([this, service, method](std::optional<sdbus::Error> e) {
          if (e.has_value()) {
            kLog.debug("fprintd's {} failed: {}", method, e->what());
          }
          run(m_machine.settled(service));
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("could not call fprintd's {}: {}", method, e.what());
    run(m_machine.settled(service));
  }
}

void FingerprintAuthenticator::handleVerifyStatus(const std::string& result, bool done) {
  const bool verifying = m_machine.phase() == Phase::Verifying;
  kLog.debug("verify status: {} (done={})", result, done);
  const MatchResult match = parseVerifyResult(result);

  fingerprint_auth::Status status = fingerprint_auth::Status::InPlace;
  switch (match) {
  case MatchResult::Invalid:
    status = fingerprint_auth::Status::Invalid;
    break;
  case MatchResult::Matched:
    status = fingerprint_auth::Status::Match;
    break;
  case MatchResult::NoMatch:
    status = fingerprint_auth::Status::NoMatch;
    break;
  case MatchResult::Disconnected:
    status = fingerprint_auth::Status::Disconnected;
    break;
  case MatchResult::UnknownError:
    status = fingerprint_auth::Status::Error;
    break;
  default:
    break;
  }
  run(m_machine.verifyStatus(status, done));
  if (!verifying) {
    return;
  }

  const bool exhausted = m_machine.lockedOut();
  // The finger is read: the glyph shows the verdict, or rests for a scan to retry.
  setActivity(
      match == MatchResult::Matched   ? BiometricActivity::Match
          : match == MatchResult::NoMatch ? BiometricActivity::Miss
                                          : BiometricActivity::Idle
  );
  switch (match) {
  case MatchResult::Invalid:
    kLog.warn("unknown fingerprint verify status: {}", result);
    if (exhausted) {
      emitStatus(i18n::tr("auth.fingerprint.too-many-attempts"), true);
    }
    break;
  case MatchResult::Matched:
    if (m_onAuthenticated) {
      m_onAuthenticated();
    }
    break;
  case MatchResult::NoMatch:
    emitStatus(i18n::tr(exhausted ? "auth.fingerprint.too-many-attempts" : "auth.fingerprint.no-match"), true);
    break;
  case MatchResult::Retry:
    emitStatus(i18n::tr("auth.fingerprint.retry"), false);
    break;
  case MatchResult::SwipeTooShort:
    emitStatus(i18n::tr("auth.fingerprint.swipe-too-short"), false);
    break;
  case MatchResult::FingerNotCentered:
    emitStatus(i18n::tr("auth.fingerprint.not-centered"), false);
    break;
  case MatchResult::RemoveAndRetry:
    emitStatus(i18n::tr("auth.fingerprint.remove-and-retry"), false);
    break;
  // The reader stopped, not the user: nothing to show. It is tried again after a cooldown, and the prompt keeps the
  // password as the way in meanwhile.
  case MatchResult::Disconnected:
  case MatchResult::UnknownError:
    kLog.info(
        "fingerprint reader stopped ({}); trying again in {} s", result,
        std::chrono::duration_cast<std::chrono::seconds>(m_machine.cooldownDelay()).count()
    );
    if (m_presentShown) {
      clearStatus();
    }
    break;
  }
}

// fprintd raises finger-present while it reads and drops it when the finger lifts. It only means reading while a
// verify runs; outside one (a re-arm, a cooldown, too many misses) the touch is not read and shows nothing.
void FingerprintAuthenticator::handleFingerPresent(bool present) {
  if (present) {
    if (m_machine.phase() == Phase::Verifying) {
      setActivity(BiometricActivity::Active);
      emitStatus(i18n::tr("auth.fingerprint.present"), false);
      m_presentShown = true;
    }
  } else {
    if (m_activity == BiometricActivity::Active) {
      setActivity(BiometricActivity::Idle);
    }
    if (m_presentShown) {
      clearStatus(); // lifted with no verify result: back to the prompt
    }
  }
}

void FingerprintAuthenticator::clearStatus() { emitStatus({}, false); }


void FingerprintAuthenticator::setActivity(BiometricActivity activity) {
  // Match and Miss are events: a second miss in a row still flashes.
  if (m_activity == activity && activity != BiometricActivity::Match && activity != BiometricActivity::Miss) {
    return;
  }
  m_activity = activity;
  if (m_onActivity) {
    m_onActivity(activity);
  }
}

void FingerprintAuthenticator::settleActivity() {
  if (m_activity == BiometricActivity::Active && m_machine.phase() != Phase::Verifying) {
    setActivity(BiometricActivity::Idle);
  }
}

void FingerprintAuthenticator::emitStatus(const std::string& message, bool isError) {
  m_presentShown = false;
  m_errorShown = isError;
  if (m_onStatus) {
    m_onStatus(message, isError);
  }
}

void FingerprintAuthenticator::onSleep(bool sleeping) { run(sleeping ? m_machine.sleep() : m_machine.wake()); }
