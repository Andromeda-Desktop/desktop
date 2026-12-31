// Model test for PasswordAttempt: PAM workers that ask, wait and end in any order, also long after the user pressed
// Escape, switched user or typed a new password. Invariants after every step: only the newest check that nobody
// dropped asks or ends; a worker that will get no answer never waits for one; an answer reaches the worker that asked.
#include "shell/lockscreen/password_attempt.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <print>
#include <random>
#include <string>
#include <vector>

namespace {

using Phase = PasswordAttempt::Phase;

struct Worker {
  enum class At { Running, Asking, Waiting, Ending };
  LatestRequest::Ticket ticket;
  int id = 0;
  At at = At::Running;
  std::shared_ptr<PamPromptChannel> channel = std::make_shared<PamPromptChannel>();
  std::optional<std::string> expected; // the answer it should read
};

std::string run(unsigned seed) {
  std::mt19937 rng(seed);
  const auto roll = [&](unsigned n) { return static_cast<unsigned>(rng() % n); };
  PasswordAttempt attempt;
  std::vector<Worker> workers;
  int newest = 0; // the check that runs, 0 for none
  int next = 0;
  int answers = 0;

  for (int step = 0; step < 120; ++step) {
    switch (roll(8)) {
    case 0: // Enter with a password
      if (!attempt.idle() && roll(4) != 0) {
        break;
      }
      workers.push_back({.ticket = attempt.begin(), .id = ++next});
      newest = next;
      break;
    case 1: // Enter with an answer
      if (attempt.asked()) {
        const std::string text = "answer " + std::to_string(++answers);
        const auto asker = std::ranges::find(workers, newest, &Worker::id);
        if (asker == workers.end()) {
          return "a question nobody asks";
        }
        if (asker->at == Worker::At::Waiting) { // else its wait has just run out
          asker->expected = text;
        }
      }
      attempt.answer(security::SecureBuffer(std::string_view("answer " + std::to_string(answers))));
      break;
    case 2: // Escape
      if (roll(3) == 0) {
        attempt.refuse();
      }
      break;
    case 3: // another user, an unlock, the end of the lock
      if (roll(3) == 0) {
        attempt.drop();
        newest = 0;
      }
      break;
    default: { // a worker goes on
      if (workers.empty()) {
        break;
      }
      const auto worker = workers.begin() + static_cast<std::ptrdiff_t>(roll(static_cast<unsigned>(workers.size())));
      switch (worker->at) {
      case Worker::At::Running:
        worker->at = roll(2) == 0 ? Worker::At::Asking : Worker::At::Ending;
        break;
      case Worker::At::Asking: {
        const std::string question = "question of " + std::to_string(worker->id);
        const bool shown = attempt.ask(worker->ticket, question, worker->channel);
        if (shown != (worker->id == newest)) {
          return "a question of the wrong check";
        }
        if (shown && (!attempt.asked() || attempt.question() != question)) {
          return "another question on the screen";
        }
        worker->at = Worker::At::Waiting;
        break;
      }
      case Worker::At::Waiting: {
        const auto got = worker->channel->wait(std::chrono::milliseconds(0));
        if (got.has_value()) {
          if (!worker->expected.has_value() || got->text() != *worker->expected) {
            return "an answer for another worker";
          }
          worker->expected.reset();
          worker->at = Worker::At::Running;
        } else if (worker->id != newest || !attempt.asked() || roll(4) == 0) {
          worker->at = Worker::At::Ending; // cancelled, or the wait ran out
        }
        break;
      }
      case Worker::At::Ending: {
        const bool applied = attempt.finish(worker->ticket);
        if (applied != (worker->id == newest)) {
          return "the result of the wrong check";
        }
        if (attempt.finish(worker->ticket)) {
          return "a result that applies twice";
        }
        if (applied) {
          newest = 0;
        }
        workers.erase(worker);
        break;
      }
      }
      break;
    }
    }
    if (attempt.idle() != (newest == 0)) {
      return "busy without a check, or idle during one";
    }
    if (attempt.asked() == attempt.question().empty()) {
      return "a question that does not match the state";
    }
  }

  // Every worker that is left was dropped: none may block until its timeout.
  attempt.drop();
  for (Worker& worker : workers) {
    if (worker.at == Worker::At::Asking && attempt.ask(worker.ticket, "late", worker.channel)) {
      return "a dropped check asks";
    }
    if (worker.at == Worker::At::Waiting || worker.at == Worker::At::Asking) {
      const auto before = std::chrono::steady_clock::now();
      const auto got = worker.channel->wait(std::chrono::seconds(5));
      if (std::chrono::steady_clock::now() - before > std::chrono::seconds(2)) {
        return "a worker waits for an answer nobody gives";
      }
      if (got.has_value() && !worker.expected.has_value()) {
        return "an answer after the end";
      }
    }
    if (attempt.finish(worker.ticket)) {
      return "the result of a dropped check";
    }
  }
  return {};
}

} // namespace

TEST_MAIN(password_attempt_model) {
  for (unsigned seed = 1; seed <= 3000; ++seed) {
    if (const std::string fault = run(seed); !fault.empty()) {
      std::println(stderr, "seed {}: {}", seed, fault);
      return 1;
    }
  }
  return 0;
}
