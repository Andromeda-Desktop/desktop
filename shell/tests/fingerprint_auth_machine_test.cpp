#include "auth/fingerprint_auth_machine.h"
#include "tests/test_check.h"

#include <cstddef>
#include <chrono>
#include <cstdint>
#include <deque>
#include <random>

using fingerprint_auth::Command;
using fingerprint_auth::Commands;
using fingerprint_auth::Machine;
using fingerprint_auth::Phase;
using fingerprint_auth::Status;

namespace {

  enum class Kind : std::uint8_t { Device, Claim, VerifyStart, VerifyStatus };

  struct Message {
    Kind kind;
    std::uint64_t attempt = 0;
    bool ok = false;
    Status status = Status::InPlace;
    bool done = false;
  };

  // fprintd as the machine sees it: calls run in order, replies and signals come back late and in order, except past
  // Claim replies, which wait for polkit.
  struct World {
    Machine machine;
    std::deque<std::pair<Command, std::uint64_t>> calls;
    std::deque<Message> replies;
    bool claimed = false;
    bool verifying = false;
    bool asleep = false;

    void send(Commands commands) {
      for (const Command command :
           {fingerprint_auth::VerifyStop, fingerprint_auth::Release, fingerprint_auth::RequestDevice,
            fingerprint_auth::Claim, fingerprint_auth::VerifyStart}) {
        if ((commands & command) != 0) {
          calls.emplace_back(command, machine.attempt());
        }
      }
    }

    void serveCall() {
      const auto [command, attempt] = calls.front();
      calls.pop_front();
      switch (command) {
      case fingerprint_auth::VerifyStop:
        verifying = false;
        break;
      case fingerprint_auth::Release:
        claimed = false;
        verifying = false;
        break;
      case fingerprint_auth::RequestDevice:
        replies.push_back({Kind::Device, attempt, true});
        break;
      case fingerprint_auth::Claim:
        // fprintd refuses a second Claim from the same connection.
        TEST_CHECK(!claimed);
        replies.push_back({Kind::Claim, attempt, !claimed});
        claimed = true;
        break;
      case fingerprint_auth::VerifyStart: {
        const bool ok = claimed && !verifying;
        verifying = verifying || ok;
        replies.push_back({Kind::VerifyStart, attempt, ok});
        break;
      }
      default:
        break;
      }
    }

    [[nodiscard]] std::size_t overtakable() const {
      std::size_t count = 0;
      while (count + 1 < replies.size() && replies[count].kind == Kind::Claim) {
        ++count;
      }
      return count + 1;
    }

    void deliverReply(std::size_t index = 0) {
      const Message message = replies[index];
      replies.erase(replies.begin() + static_cast<std::ptrdiff_t>(index));
      switch (message.kind) {
      case Kind::Device:
        send(machine.deviceReply(message.attempt, message.ok));
        break;
      case Kind::Claim:
        send(machine.claimReply(message.ok));
        break;
      case Kind::VerifyStart:
        send(machine.verifyStartReply(message.attempt, message.ok, false));
        break;
      case Kind::VerifyStatus:
        send(machine.verifyStatus(message.status, message.done));
        break;
      }
    }

    void checkAlways() const {
      if (machine.phase() == Phase::Verifying) {
        TEST_CHECK(machine.claimed());
        TEST_CHECK(machine.available());
      }
      if (machine.phase() == Phase::Off || machine.phase() == Phase::Idle) {
        TEST_CHECK(!machine.available());
      }
      if (machine.lockedOut()) {
        TEST_CHECK(machine.phase() == Phase::Off || machine.phase() == Phase::Idle);
      }
      TEST_CHECK(machine.cooldownDelay() >= fingerprint_auth::kFirstCooldown);
      TEST_CHECK(machine.cooldownDelay() <= fingerprint_auth::kMaxCooldown);
      if (machine.phase() == Phase::Sleeping) {
        TEST_CHECK(asleep);
      }
      if (asleep) {
        TEST_CHECK(
            machine.phase() != Phase::RequestingDevice && machine.phase() != Phase::Claiming
            && machine.phase() != Phase::StartingVerify && machine.phase() != Phase::Verifying
        );
      }
      TEST_CHECK(machine.misses() <= fingerprint_auth::kMaxMisses);
      if (machine.lockedOut()) {
        TEST_CHECK(!machine.available());
      }
    }

    // fprintd exits and the bus activates a new one. Replies it sent arrive first; calls it never served fail; then
    // NameOwnerChanged reports the lost owner. A running attempt must end up verifying on the new daemon.
    void restartService() {
      while (!replies.empty()) {
        deliverReply();
      }
      claimed = false;
      verifying = false;
      std::deque<std::pair<Command, std::uint64_t>> unserved;
      unserved.swap(calls);
      for (const auto& [command, attempt] : unserved) {
        if (command == fingerprint_auth::RequestDevice) {
          send(machine.deviceReply(attempt, false));
        } else if (command == fingerprint_auth::Claim) {
          send(machine.claimReply(false));
        } else if (command == fingerprint_auth::VerifyStart) {
          send(machine.verifyStartReply(attempt, false, false));
        }
      }
      const Phase before = machine.phase();
      const bool running = before != Phase::Off && before != Phase::Sleeping && !machine.lockedOut();
      send(machine.serviceLost());
      while (!calls.empty() || !replies.empty()) {
        if (!calls.empty()) {
          serveCall();
        } else {
          deliverReply();
        }
      }
      checkSettled();
      if (running) {
        TEST_CHECK(machine.phase() == Phase::Verifying);
      }
    }

    // Once every call and reply is through, fprintd and the machine agree.
    void checkSettled() const {
      TEST_CHECK(claimed == machine.claimed());
      TEST_CHECK(verifying == (machine.phase() == Phase::Verifying));
      if (!machine.active()) {
        TEST_CHECK(!claimed);
      }
    }
  };

  void runSequence(std::uint32_t seed) {
    std::mt19937 random(seed);
    World world;
    for (int step = 0; step < 400; ++step) {
      switch (random() % 14U) {
      case 0:
        world.send(world.machine.start());
        break;
      case 1:
      case 2:
        world.send(world.machine.stop());
        break;
      case 3:
        world.send(world.machine.retryDue());
        break;
      case 4:
        world.asleep = !world.asleep;
        if (world.asleep) {
          world.verifying = false;
        }
        world.send(world.asleep ? world.machine.sleep() : world.machine.wake());
        break;
      case 5:
        if (world.verifying) {
          const auto status = static_cast<Status>(random() % 6U);
          world.replies.push_back({Kind::VerifyStatus, 0, true, status, status != Status::InPlace});
        }
        break;
      case 6:
        world.restartService();
        break;
      case 7:
        // A new lock: the last one ended with a stop.
        if (world.machine.phase() == Phase::Off) {
          world.machine.resetAttempts();
        }
        break;
      default:
        if (!world.calls.empty() && (world.replies.empty() || random() % 2U == 0U)) {
          world.serveCall();
        } else if (!world.replies.empty()) {
          world.deliverReply(random() % world.overtakable());
        }
        break;
      }
      world.checkAlways();
    }
    world.send(world.machine.stop());
    while (!world.calls.empty() || !world.replies.empty()) {
      if (!world.calls.empty()) {
        world.serveCall();
      } else {
        world.deliverReply();
      }
      world.checkAlways();
    }
    world.checkSettled();
  }

  // stop() while Claim waits for polkit: the late claim is given back, and a VerifyStart reply from the stopped
  // attempt does not show the sensor as ready.
  void lateRepliesAfterStop() {
    Machine machine;
    TEST_CHECK(machine.start() == fingerprint_auth::RequestDevice);
    TEST_CHECK(machine.deviceReply(machine.attempt(), true) == fingerprint_auth::Claim);
    TEST_CHECK(machine.stop() == fingerprint_auth::None);
    TEST_CHECK(machine.claimReply(true) == fingerprint_auth::Release);
    TEST_CHECK(!machine.claimed());

    TEST_CHECK(machine.start() == fingerprint_auth::RequestDevice);
    TEST_CHECK(machine.deviceReply(machine.attempt(), true) == fingerprint_auth::Claim);
    TEST_CHECK(machine.claimReply(true) == fingerprint_auth::VerifyStart);
    const std::uint64_t stale = machine.attempt();
    TEST_CHECK(machine.stop() == fingerprint_auth::Release);
    TEST_CHECK(machine.verifyStartReply(stale, true, false) == fingerprint_auth::None);
    TEST_CHECK(machine.phase() == Phase::Off);
  }

  // Runs start() or the retry through to a listening sensor.
  void listen(Machine& machine, Commands commands) {
    if ((commands & fingerprint_auth::RequestDevice) != 0) {
      commands = machine.deviceReply(machine.attempt(), true);
    }
    if ((commands & fingerprint_auth::Claim) != 0) {
      commands = machine.claimReply(true);
    }
    TEST_CHECK((commands & fingerprint_auth::VerifyStart) != 0);
    machine.verifyStartReply(machine.attempt(), true, false);
    TEST_CHECK(machine.phase() == Phase::Verifying);
  }

  // Each miss re-arms the verify until the last allowed one, which ends the attempt without another retry.
  void missesStopAtLimit(Status miss) {
    Machine machine;
    listen(machine, machine.start());
    for (int count = 1; count < fingerprint_auth::kMaxMisses; ++count) {
      Commands commands = machine.verifyStatus(miss, true);
      TEST_CHECK((commands & fingerprint_auth::VerifyStop) != 0);
      TEST_CHECK(machine.misses() == count);
      if (machine.phase() == Phase::RetryWait) {
        TEST_CHECK(commands == fingerprint_auth::VerifyStop);
        commands = machine.retryDue();
      }
      listen(machine, commands);
    }
    TEST_CHECK(machine.verifyStatus(miss, true) == fingerprint_auth::VerifyStop);
    TEST_CHECK(machine.phase() == Phase::Idle);
    TEST_CHECK(machine.lockedOut());
    TEST_CHECK(!machine.available());
    TEST_CHECK(machine.retryDue() == fingerprint_auth::None);
    TEST_CHECK(machine.claimed());

    // Too many misses keep fingerprint off until the next lock: not woken by sleep, an fprintd restart, or the
    // stop()/start() around a password check.
    TEST_CHECK(machine.sleep() == fingerprint_auth::None);
    TEST_CHECK(machine.wake() == fingerprint_auth::None);
    TEST_CHECK(machine.phase() == Phase::Idle);
    TEST_CHECK(machine.serviceLost() == fingerprint_auth::None);
    TEST_CHECK(machine.phase() == Phase::Idle);
    TEST_CHECK(machine.stop() == fingerprint_auth::None); // fprintd's claim died with the restart above
    TEST_CHECK(machine.start() == fingerprint_auth::None);
    TEST_CHECK(machine.phase() == Phase::Off);

    machine.resetAttempts();
    TEST_CHECK(!machine.lockedOut());
    TEST_CHECK(machine.start() == fingerprint_auth::RequestDevice);
    TEST_CHECK(machine.misses() == 0);
  }

  void verifyUntilListening(Machine& machine) {
    machine.deviceReply(machine.attempt(), true);
    TEST_CHECK(machine.claimReply(true) == fingerprint_auth::VerifyStart);
    machine.verifyStartReply(machine.attempt(), true, false);
    TEST_CHECK(machine.phase() == Phase::Verifying);
  }

  // A reader failure (libfprint's TOO_HOT cutoff, a USB protocol error, an unplug) costs no try and does not end
  // fingerprint: the device is released, then requested and claimed again after a cooldown that grows while it keeps
  // failing and starts over once the sensor sees a finger.
  void readerFailureCoolsDownAndRearms(Status failure) {
    Machine machine;
    TEST_CHECK(machine.start() == fingerprint_auth::RequestDevice);
    verifyUntilListening(machine);

    const std::chrono::milliseconds expected[] = {
        std::chrono::milliseconds(5000), std::chrono::milliseconds(10000), std::chrono::milliseconds(20000),
        std::chrono::milliseconds(40000), std::chrono::milliseconds(60000), std::chrono::milliseconds(60000),
    };
    for (const auto delay : expected) {
      TEST_CHECK(machine.verifyStatus(failure, true) == fingerprint_auth::VerifyStop);
      TEST_CHECK(machine.phase() == Phase::Cooldown);
      TEST_CHECK(machine.available()); // the prompt keeps offering the sensor
      TEST_CHECK(!machine.lockedOut());
      TEST_CHECK(machine.misses() == 0);
      TEST_CHECK(machine.cooldownDelay() == delay);
      TEST_CHECK(machine.retryDue() == (fingerprint_auth::Release | fingerprint_auth::RequestDevice));
      TEST_CHECK(!machine.claimed());
      verifyUntilListening(machine);
    }

    TEST_CHECK(machine.paused()); // six failures in a row

    TEST_CHECK(machine.verifyStatus(Status::InPlace, false) == fingerprint_auth::None);
    TEST_CHECK(!machine.paused()); // the sensor saw a finger
    TEST_CHECK(machine.verifyStatus(failure, true) == fingerprint_auth::VerifyStop);
    TEST_CHECK(machine.cooldownDelay() == fingerprint_auth::kFirstCooldown);
    TEST_CHECK(!machine.paused()); // one failure stays quiet

    // stop() during a cooldown gives the claim back.
    TEST_CHECK(machine.stop() == fingerprint_auth::Release);
    TEST_CHECK(machine.retryDue() == fingerprint_auth::None);
    TEST_CHECK(!machine.paused());

    // Sleep during a cooldown: wake verifies again on the claim it still holds.
    TEST_CHECK(machine.start() == fingerprint_auth::RequestDevice);
    verifyUntilListening(machine);
    TEST_CHECK(machine.verifyStatus(failure, true) == fingerprint_auth::VerifyStop);
    TEST_CHECK(machine.sleep() == fingerprint_auth::None);
    TEST_CHECK(machine.phase() == Phase::Sleeping);
    TEST_CHECK(machine.retryDue() == fingerprint_auth::None);
    TEST_CHECK(machine.wake() == (fingerprint_auth::VerifyStop | fingerprint_auth::VerifyStart));
  }

  // A wrong password stops and starts the sensor: the misses of this lock stay.
  void passwordChecksGrantNoMisses() {
    Machine machine;
    for (int count = 1; count <= fingerprint_auth::kMaxMisses; ++count) {
      listen(machine, machine.start());
      machine.verifyStatus(Status::NoMatch, true);
      TEST_CHECK(machine.misses() == count);
      TEST_CHECK(machine.stop() == fingerprint_auth::Release);
    }
    TEST_CHECK(machine.start() == fingerprint_auth::None);
    TEST_CHECK(machine.phase() == Phase::Off);
    machine.resetAttempts();
    listen(machine, machine.start());
  }

  // Neither a sleep nor an fprintd restart starts an exhausted sensor again.
  void exhaustedStaysOff() {
    Machine machine;
    listen(machine, machine.start());
    for (int count = 1; count < fingerprint_auth::kMaxMisses; ++count) {
      machine.verifyStatus(Status::NoMatch, true);
      listen(machine, machine.retryDue());
    }
    machine.verifyStatus(Status::NoMatch, true);
    TEST_CHECK(machine.sleep() == fingerprint_auth::None);
    TEST_CHECK(machine.wake() == fingerprint_auth::None);
    TEST_CHECK(machine.serviceLost() == fingerprint_auth::None);
    TEST_CHECK(machine.phase() == Phase::Idle);
    TEST_CHECK(!machine.available());
  }

} // namespace

int main() {
  lateRepliesAfterStop();
  missesStopAtLimit(Status::NoMatch);
  missesStopAtLimit(Status::Invalid);
  passwordChecksGrantNoMisses();
  exhaustedStaysOff();
  readerFailureCoolsDownAndRearms(Status::Disconnected);
  readerFailureCoolsDownAndRearms(Status::Error);
  for (std::uint32_t seed = 1; seed <= 5000; ++seed) {
    runSequence(seed);
  }
  return 0;
}
