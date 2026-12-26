#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

// The fingerprint unlock state. One attempt runs GetDefaultDevice -> Claim -> VerifyStart. Device and VerifyStart
// replies carry the attempt that sent them; a reply from an older attempt changes no phase. fprintd claims per
// connection, so a Claim reply is kept for any attempt, or given back when no attempt runs. fprintd serves other calls
// while a VerifyStop or Release still runs and refuses them with AlreadyInUse, so an attempt waits for those replies.
namespace fingerprint_auth {

  enum class Phase : std::uint8_t {
    Off,
    // fprintd has not answered an earlier VerifyStop or Release; the attempt goes on when it has.
    Settling,
    RequestingDevice,
    Claiming,
    StartingVerify,
    Verifying,
    RetryWait,
    // VerifyStart lost the claim (suspend can drop it): the device is requested and claimed again once.
    ReclaimWait,
    // The system sleeps; the next attempt starts at wake.
    Sleeping,
    // A match, too many misses or a failed call: the next attempt starts at wake, except after too many misses, which
    // wait for resetAttempts().
    Idle,
    // verify-disconnected or verify-unknown-error: fprintd reports libfprint's TOO_HOT cutoff, USB protocol errors and
    // a removed reader this way. A call that failed for now (Reply::Transient) ends here too. The device is released,
    // then requested and claimed again after cooldownDelay().
    Cooldown,
  };

  // The fprintd calls to send, in this bit order.
  enum Command : std::uint8_t {
    None = 0,
    VerifyStop = 1U << 0U,
    Release = 1U << 1U,
    RequestDevice = 1U << 2U,
    Claim = 1U << 3U,
    VerifyStart = 1U << 4U,
  };
  using Commands = std::uint8_t;

  enum class Status : std::uint8_t { Match, NoMatch, Error, InPlace, Disconnected, Invalid };

  // Failed: no device, no finger enrolled, not allowed. ClaimLost: VerifyStart without a claim. Transient: the device
  // is in use, or its object is gone because the reader came back under another one (after a sleep).
  enum class Reply : std::uint8_t { Ok, Failed, ClaimLost, Transient };

  // For one lock: a password check, a sleep or an fprintd restart in between grants no extra misses.
  inline constexpr int kMaxMisses = 3;
  // The first cooldown; each further device failure in a row doubles it, up to kMaxCooldown.
  inline constexpr std::chrono::milliseconds kFirstCooldown{5000};
  inline constexpr std::chrono::milliseconds kMaxCooldown{60000};
  // The first cooldown after a sleep, before kFirstCooldown: the reader often needs a moment to come back.
  inline constexpr std::chrono::milliseconds kWakeCooldown{1000};
  // How often in a row Reply::Failed is tried again on a reader that worked before in this run.
  inline constexpr int kFailedTries = 3;

  class Machine {
  public:
    [[nodiscard]] Phase phase() const noexcept { return m_phase; }
    [[nodiscard]] bool claimed() const noexcept { return m_claimed; }
    [[nodiscard]] std::uint64_t attempt() const noexcept { return m_attempt; }
    // Counts the fprintd processes seen; goes with each VerifyStop and Release to settled().
    [[nodiscard]] std::uint64_t service() const noexcept { return m_service; }
    [[nodiscard]] int misses() const noexcept { return m_misses; }
    [[nodiscard]] bool active() const noexcept { return m_phase != Phase::Off; }
    // Too many misses: fingerprint stays off, across stop()/start(), sleep and fprintd restarts, until resetAttempts().
    [[nodiscard]] bool lockedOut() const noexcept { return m_misses >= kMaxMisses; }
    // The reader failed twice or more in a row since it last saw a finger (a long TOO_HOT cutoff, USB errors): it
    // still comes back by itself, but a touch may do nothing for up to kMaxCooldown. One failure stays quiet.
    [[nodiscard]] bool paused() const noexcept {
      return m_failures >= 2 && m_phase != Phase::Off && m_phase != Phase::Idle;
    }
    // The sensor verified in this run (so a finger is enrolled) and will listen again without a new start().
    [[nodiscard]] bool available() const noexcept {
      return m_verified && m_phase != Phase::Off && m_phase != Phase::Idle;
    }
    [[nodiscard]] std::chrono::milliseconds cooldownDelay() const noexcept {
      if (m_woke && m_failures <= 1) {
        return kWakeCooldown;
      }
      const int doublings = std::clamp(m_failures - (m_woke ? 2 : 1), 0, 4);
      return std::min(kFirstCooldown * (1 << doublings), kMaxCooldown);
    }
    [[nodiscard]] bool current(std::uint64_t attempt, Phase expected) const noexcept {
      return attempt == m_attempt && m_phase == expected;
    }

    // Keeps the misses: the lock screen also starts again after a wrong password.
    Commands start() {
      if (active() || lockedOut()) {
        return None;
      }
      readerWorks();
      m_reclaimed = false;
      m_verified = false;
      return begin();
    }

    // A new lock: the misses of the previous one no longer count.
    void resetAttempts() noexcept { m_misses = 0; }

    Commands stop() {
      if (!active()) {
        return None;
      }
      ++m_attempt;
      m_phase = Phase::Off;
      return releaseIfIdle();
    }

    // fprintd handles sleep itself and a call sent now may never be answered, so sleep sends nothing.
    Commands sleep() {
      m_asleep = true;
      if (m_phase != Phase::Off && !lockedOut()) {
        ++m_attempt;
        m_phase = Phase::Sleeping;
      }
      return None;
    }

    // A verify that was starting at sleep may run now: stop it before the next VerifyStart.
    Commands wake() {
      m_asleep = false;
      if (m_phase != Phase::Sleeping) {
        return None;
      }
      m_failures = 0;
      m_woke = true;
      return restart(m_claimed ? unanswered(VerifyStop) : None);
    }

    // fprintd answered a VerifyStop or Release, with success or an error, or the call could not be sent.
    Commands settled(std::uint64_t service) {
      if (service != m_service || m_unanswered == 0) {
        return None;
      }
      --m_unanswered;
      return m_phase == Phase::Settling ? begin() : None;
    }

    Commands deviceReply(std::uint64_t attempt, bool ok) {
      if (!current(attempt, Phase::RequestingDevice)) {
        return None;
      }
      if (!ok) {
        fail(Reply::Failed);
        return None;
      }
      m_deviceKnown = true;
      return claim();
    }

    Commands claimReply(Reply reply) {
      m_claimInFlight = false;
      m_claimed = m_claimed || reply == Reply::Ok;
      if (m_phase != Phase::Claiming) {
        return releaseIfIdle();
      }
      if (!m_claimed) {
        fail(reply);
        return None;
      }
      m_phase = Phase::StartingVerify;
      return VerifyStart;
    }

    Commands verifyStartReply(std::uint64_t attempt, Reply reply) {
      if (!current(attempt, Phase::StartingVerify)) {
        return None;
      }
      if (reply == Reply::Ok) {
        m_phase = Phase::Verifying;
        m_verified = true;
        m_reclaimed = false;
      } else if (reply == Reply::ClaimLost && !m_reclaimed) {
        m_reclaimed = true;
        m_phase = Phase::ReclaimWait;
      } else {
        fail(reply);
      }
      return None;
    }

    // A call could not be sent: the attempt waits for wake or the next start().
    void callFailed(std::uint64_t attempt) {
      if (attempt != m_attempt) {
        return;
      }
      if (m_phase == Phase::Claiming) {
        m_claimInFlight = false;
      }
      if (m_phase == Phase::RequestingDevice || m_phase == Phase::Claiming || m_phase == Phase::StartingVerify) {
        m_phase = Phase::Idle;
      }
    }

    // fprintd left the bus: its claim and device died with it. An attempt that is not asleep, aborted or off starts
    // again (RequestDevice activates fprintd).
    Commands serviceLost() {
      ++m_service;
      m_unanswered = 0;
      m_claimed = false;
      m_claimInFlight = false;
      m_deviceKnown = false;
      m_reclaimed = false;
      m_verified = false;
      if (m_phase == Phase::Off || m_phase == Phase::Sleeping || lockedOut()) {
        return None;
      }
      return begin();
    }

    Commands retryDue() {
      if (m_phase == Phase::RetryWait) {
        return begin();
      }
      if (m_phase == Phase::ReclaimWait) {
        m_claimed = false;
        m_deviceKnown = false;
        return begin();
      }
      if (m_phase == Phase::Cooldown) {
        // The reader may have come back under another device object: give the claim back and ask fprintd again.
        const Commands release = m_claimed ? unanswered(Release) : None;
        m_claimed = false;
        m_deviceKnown = false;
        return restart(release);
      }
      return None;
    }

    Commands verifyStatus(Status status, bool done) {
      if (m_phase == Phase::Sleeping) {
        return unanswered(VerifyStop);
      }
      if (m_phase != Phase::Verifying) {
        return None;
      }
      switch (status) {
      case Status::Match:
        readerWorks();
        ++m_attempt;
        m_phase = Phase::Idle;
        return unanswered(VerifyStop);
      case Status::NoMatch:
        readerWorks();
        ++m_attempt;
        ++m_misses;
        m_phase = lockedOut() ? Phase::Idle : Phase::RetryWait;
        return unanswered(VerifyStop);
      // The reader failed, not the finger: no miss is counted, and the reader is tried again after a cooldown.
      case Status::Error:
      case Status::Disconnected:
        ++m_failures;
        ++m_attempt;
        m_phase = Phase::Cooldown;
        return unanswered(VerifyStop);
      case Status::Invalid:
        if (!done) {
          return None;
        }
        ++m_misses;
        if (lockedOut()) {
          ++m_attempt;
          m_phase = Phase::Idle;
          return unanswered(VerifyStop);
        }
        return restart(unanswered(VerifyStop));
      case Status::InPlace:
        readerWorks();
        break;
      }
      return None;
    }

  private:
    // Counts the calls whose replies the next attempt waits for.
    Commands unanswered(Command stop) {
      ++m_unanswered;
      return stop;
    }

    // A new attempt behind `stop`, which is counted already.
    Commands restart(Commands stop) { return stop | begin(); }

    void readerWorks() noexcept {
      m_failures = 0;
      m_woke = false;
    }

    // Tried again after a cooldown when time may help, else the attempt ends.
    void fail(Reply reply) {
      if (reply != Reply::Transient && (!m_verified || m_failures >= kFailedTries)) {
        m_phase = Phase::Idle;
        return;
      }
      ++m_failures;
      ++m_attempt;
      m_phase = Phase::Cooldown;
    }

    Commands begin() {
      ++m_attempt;
      if (m_asleep) {
        m_phase = Phase::Sleeping;
        return None;
      }
      if (m_unanswered > 0) {
        m_phase = Phase::Settling;
        return None;
      }
      if (!m_deviceKnown) {
        m_phase = Phase::RequestingDevice;
        return RequestDevice;
      }
      if (m_claimInFlight) {
        m_phase = Phase::Claiming;
        return None;
      }
      if (!m_claimed) {
        return claim();
      }
      m_phase = Phase::StartingVerify;
      return VerifyStart;
    }

    Commands claim() {
      m_claimInFlight = true;
      m_phase = Phase::Claiming;
      return Claim;
    }

    // fprintd may run a Release sent while a Claim waits for polkit before that Claim: wait for its reply.
    Commands releaseIfIdle() {
      if (active() || m_claimInFlight) {
        return None;
      }
      m_deviceKnown = false;
      if (!m_claimed) {
        return None;
      }
      m_claimed = false;
      return unanswered(Release);
    }

    Phase m_phase = Phase::Off;
    std::uint64_t m_attempt = 0;
    std::uint64_t m_service = 0;
    // VerifyStop and Release calls that fprintd has not answered.
    int m_unanswered = 0;
    int m_misses = 0;
    bool m_claimed = false;
    bool m_claimInFlight = false;
    // A device proxy exists for this attempt; stop() drops it so the next start asks fprintd again.
    bool m_deviceKnown = false;
    bool m_reclaimed = false;
    // Mirrors the session sleep, so an attempt that starts during sleep waits for wake.
    bool m_asleep = false;
    bool m_verified = false;
    // Device failures (verify-disconnected, verify-unknown-error, failed calls) since the sensor last saw a finger.
    int m_failures = 0;
    // No finger seen since the last wake: the first cooldown is short.
    bool m_woke = false;
  };

} // namespace fingerprint_auth
