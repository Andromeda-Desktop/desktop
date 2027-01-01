// Model test for GreetdConversation: a greetd that keeps its own session, a person who types, presses Enter, switches
// user and waits, replies as slow as they like, in random order. After every step: one request at a time, a password or
// a session start only for the user on the screen, and a login that waits for a reply, a password or its retry.
#include "greeter/greetd_conversation.h"
#include "tests/test_main.h"

#include <optional>
#include <print>
#include <random>
#include <string>

namespace {

using Phase = GreetdConversation::Phase;
using Say = GreetdConversation::Say;
using Send = GreetdConversation::Send;

enum class Server : int { Empty, Asking, Checked, Running };

struct Model {
  std::mt19937 rng;
  GreetdConversation login;
  std::int64_t now = 0;
  int user = 1; // 0: none
  int typedFor = 0;
  bool installed = true;
  bool reliable = false;
  Send open = Send::None; // the request greetd has not answered
  Server server = Server::Empty;
  int serverUser = 0;
  int refusedInARow = 0;
  bool exited = false;
  std::string fault;

  [[nodiscard]] unsigned roll(unsigned n) { return static_cast<unsigned>(rng() % n); }
  void expect(bool ok, const char* what) {
    if (!ok && fault.empty()) {
      fault = what;
    }
  }
  [[nodiscard]] GreetdConversation::Have have() const {
    return {.user = user != 0, .password = typedFor != 0, .session = installed};
  }

  void act(GreetdConversation::Step step) {
    expect(step.say != Say::Exit || server == Server::Running, "exit without a session");
    exited = exited || step.say == Say::Exit;
    if (step.send == Send::None) {
      return;
    }
    expect(open == Send::None, "a second request before the reply");
    expect(!exited, "a request after the session runs");
    open = step.send;
    switch (step.send) {
    case Send::None:
    case Send::Acknowledge:
      break;
    case Send::Create:
      expect(server == Server::Empty, "a session created over an open one");
      serverUser = user;
      break;
    case Send::Password:
      expect(typedFor == user, "a password typed for somebody else");
      expect(server == Server::Asking && serverUser == user, "a password for another session");
      typedFor = 0;
      break;
    case Send::Start:
      expect(server == Server::Checked && serverUser == user, "a session started for another user");
      break;
    case Send::Cancel:
      break;
    }
  }

  void answer() {
    if (open == Send::None) {
      return;
    }
    const Send request = open;
    open = Send::None;
    GreetdResponse reply;
    const auto ask = [&] {
      reply.type = GreetdResponseType::AuthMessage;
      const unsigned kind = reliable ? 0 : roll(4);
      reply.authMessage = {
          .type = kind == 0   ? GreetdAuthMessageType::Secret
              : kind == 1     ? GreetdAuthMessageType::Visible
              : kind == 2     ? GreetdAuthMessageType::Info
                              : GreetdAuthMessageType::Error,
          .message = roll(2) == 0 ? "" : "text",
      };
      server = Server::Asking;
    };
    const auto fail = [&](GreetdErrorType type) {
      reply.type = GreetdResponseType::Error;
      reply.error = {.type = type, .description = "no"};
      server = Server::Empty;
    };
    const auto check = [&] {
      const unsigned way = reliable ? 1 : roll(6);
      if (way == 0) {
        ask();
      } else if (way < 4) {
        server = Server::Checked;
      } else {
        fail(way == 4 ? GreetdErrorType::AuthError : GreetdErrorType::Error);
      }
    };
    switch (request) {
    case Send::None:
      break;
    case Send::Create:
      if (!reliable && roll(4) == 0) {
        fail(roll(2) == 0 ? GreetdErrorType::AuthError : GreetdErrorType::Error);
      } else if (!reliable && roll(6) == 0) {
        server = Server::Checked; // no password needed
      } else {
        ask();
      }
      break;
    case Send::Password:
    case Send::Acknowledge:
      check();
      break;
    case Send::Start:
      if (!reliable && roll(3) == 0) {
        fail(GreetdErrorType::Error);
      } else {
        server = Server::Running;
      }
      break;
    case Send::Cancel:
      if (server == Server::Empty) {
        fail(GreetdErrorType::Error);
      }
      server = Server::Empty;
      break;
    }
    const Phase before = login.phase();
    const int refusedBefore = login.refused();
    act(login.reply(reply, now, have()));
    const bool refusedNow = (before == Phase::Creating || before == Phase::Dropping)
        && reply.type == GreetdResponseType::Error;
    expect(!refusedNow || login.refused() == refusedBefore + 1, "a refused session not counted");
  }

  void person() {
    switch (roll(4)) {
    case 0:
      if (!login.checking()) {
        typedFor = user;
      }
      break;
    case 1:
      act(login.submit(have()));
      break;
    case 2:
      if (!login.checking()) {
        user = static_cast<int>(roll(8) == 0 ? 0 : 1 + roll(3));
        typedFor = 0;
        act(login.switchUser(have()));
      }
      break;
    default:
      typedFor = 0;
      login.withdraw();
      break;
    }
  }

  void wait(std::int64_t ms) {
    now += ms;
    act(login.retry(now, have()));
  }

  void invariants() {
    const Phase phase = login.phase();
    expect((open != Send::None) == (phase != Phase::Idle && phase != Phase::Waiting) || exited, "waits for no reply");
    expect(phase != Phase::Idle || user == 0 || login.retryAt().has_value(), "idle with nothing to come");
    expect(phase != Phase::Waiting || server == Server::Asking, "waits for a password nobody asked for");
    expect(!login.retryAt().has_value() || phase == Phase::Idle, "a retry that cannot run");
  }

  // greetd works, somebody is chosen and types: the login must come through.
  void finish() {
    reliable = true;
    installed = true;
    if (user == 0 && !login.checking()) {
      user = 1;
      typedFor = 0;
      act(login.switchUser(have()));
    }
    for (int i = 0; i < 40 && !exited && fault.empty(); ++i) {
      answer();
      wait(GreetdConversation::kRetryDelayMs);
      if (!login.checking()) {
        typedFor = user;
        act(login.submit(have()));
      }
      invariants();
    }
    expect(exited, "a login that never comes through");
  }
};

} // namespace

TEST_MAIN(greetd_conversation_model) {
  for (unsigned seed = 1; seed <= 4000; ++seed) {
    Model model;
    model.rng.seed(seed);
    model.installed = model.roll(4) != 0;
    model.act(model.login.start(model.have()));
    for (int step = 0; step < 80 && !model.exited && model.fault.empty(); ++step) {
      switch (model.roll(4)) {
      case 0:
      case 1:
        model.answer();
        break;
      case 2:
        model.person();
        break;
      default:
        model.wait(static_cast<std::int64_t>(model.roll(1500)));
        break;
      }
      model.invariants();
    }
    if (!model.exited && model.fault.empty()) {
      model.finish();
    }
    if (!model.fault.empty()) {
      std::println(stderr, "seed {}: {}", seed, model.fault);
      return 1;
    }
  }

  // greetd refuses every session: the greeter gives up instead of asking forever.
  GreetdConversation login;
  const GreetdConversation::Have have{.user = true, .password = false, .session = true};
  std::int64_t now = 0;
  (void)login.start(have);
  int asked = 1;
  while (!login.givenUp() && asked < 50) {
    (void)login.reply({.type = GreetdResponseType::Error, .authMessage = {}, .error = {}}, now, have);
    now += GreetdConversation::kRetryDelayMs;
    asked += login.retry(now, have).send == Send::Create ? 1 : 0;
  }
  if (asked != GreetdConversation::kMaxRefused + 2) {
    std::println(stderr, "gave up after {} sessions", asked);
    return 1;
  }
  return 0;
}
