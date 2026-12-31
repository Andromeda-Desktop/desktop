// Two administrator requests at once: the agent shows one after the other, and an answer reaches only the helper of
// the request that is shown. polkitd is a fake on the test bus; the helper's socket is one this test listens on.
#include "dbus/polkit/polkit_agent.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <poll.h>
#include <pwd.h>
#include <random>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace {

  constexpr std::string_view kHelperSocket = "/run/polkit/agent-helper.socket";
  const std::string gTestSocket = "/tmp/polkit-queue-test-" + std::to_string(::getpid());
  constexpr auto kAgentInterface = "org.freedesktop.PolicyKit1.AuthenticationAgent";
  constexpr auto kCancelled = "org.freedesktop.PolicyKit1.Error.Cancelled";

  using Subject = sdbus::Struct<std::string, std::map<std::string, sdbus::Variant>>;

  // The helper's side of one conversation.
  struct Helper {
    int fd = -1;
    std::string cookie;

    void say(const std::string& line) const {
      TEST_CHECK(::send(fd, (line + '\n').data(), line.size() + 1, MSG_NOSIGNAL) > 0);
    }
    [[nodiscard]] bool closed() const {
      char c = 0;
      return ::recv(fd, &c, 1, MSG_DONTWAIT | MSG_PEEK) == 0;
    }
    [[nodiscard]] std::string received() const {
      std::string out(256, '\0');
      const ssize_t n = ::recv(fd, out.data(), out.size(), MSG_DONTWAIT);
      out.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
      return out;
    }
  };

  // polkitd's Register calls: answered at once, or held for a later answer.
  struct Registrations {
    int calls = 0;
    bool hold = false;
    std::vector<sdbus::Result<>> held;
  };

  // Requests, the helper's lines, the user's answers, the lock screen and polkitd restarts in random order.
  void randomOrder(
      SystemBus& bus, sdbus::IConnection& fake, const sdbus::ServiceName& polkitd, Registrations& registrations,
      int listener
  ) {
    constexpr auto kFailed = "org.freedesktop.PolicyKit1.Error.Failed";
    const auto self = static_cast<std::uint32_t>(::getuid());
    const auto userOf = [](std::uint32_t uid) {
      const passwd* entry = ::getpwuid(uid);
      TEST_CHECK(entry != nullptr);
      return std::string{entry->pw_name};
    };
    const auto identity = [](std::uint32_t uid) {
      return Subject{"unix-user", std::map<std::string, sdbus::Variant>{{"uid", sdbus::Variant{uid}}}};
    };
    const std::vector<Subject> identities{identity(self), identity(0)};

    for (std::uint32_t seed = 1; seed <= 12; ++seed) {
      std::mt19937 rng(seed);
      registrations.held.clear();
      registrations.hold = (rng() & 1U) != 0;
      int registerCalls = registrations.calls;
      // Counts polkitd's runs; a held Register answer of an earlier one changes nothing.
      int generation = 0;
      std::vector<int> heldGeneration;
      int ready = 0;
      int expectedReady = 0;
      bool registered = false;

      auto agent = std::make_unique<PolkitAgent>(bus);
      agent->setReadyCallback([&ready](bool ok, const std::string& /*error*/) { ready += ok ? 1 : 0; });
      auto proxy = sdbus::createProxy(
          fake, sdbus::ServiceName{bus.connection().getUniqueName()},
          sdbus::ObjectPath{"/org/andromeda/PolkitAuthenticationAgent"}
      );

      std::deque<std::string> waiting;
      std::string shown;
      int issued = 0;
      std::map<std::string, std::uint32_t> chosen;
      // What polkitd got back for each request: "ok" or the error name.
      std::map<std::string, std::string> answers;
      std::map<std::string, std::string> expected;
      Helper helper;
      bool held = false;
      bool prompting = false;
      bool onRequest = false;
      bool answered = false;

      const auto pumpUntil = [&](const std::function<bool()>& done) {
        const auto end = std::chrono::steady_clock::now() + 5s;
        while (!done()) {
          TEST_CHECK(std::chrono::steady_clock::now() < end);
          bus.processPendingEvents();
          while (fake.processPendingEvent()) {
          }
          std::this_thread::sleep_for(20us);
        }
      };
      // Twice: the agent has then read all polkitd sent, and polkitd all the agent sent back.
      const auto roundTrip = [&] {
        for (int i = 0; i < 2; ++i) {
          bool pong = false;
          proxy->callMethodAsync("Ping")
              .onInterface("org.freedesktop.DBus.Peer")
              .uponReplyInvoke([&pong](std::optional<sdbus::Error> error) {
                TEST_CHECK(!error.has_value());
                pong = true;
              });
          pumpUntil([&] { return pong; });
        }
      };
      const auto registers = [&] {
        ++registerCalls;
        pumpUntil([&] { return registrations.calls == registerCalls; });
        if (registrations.hold) {
          heldGeneration.push_back(generation);
        } else {
          registered = true;
          ++expectedReady;
        }
      };
      const auto dispatch = [&] {
        std::vector<pollfd> fds;
        agent->addPollFds(fds);
        ::poll(fds.data(), fds.size(), 0);
        agent->dispatch(fds, 0);
      };

      const auto released = [&] {
        char c = 0;
        const ssize_t n = ::recv(helper.fd, &c, 1, MSG_DONTWAIT | MSG_PEEK);
        return n == 0 || (n < 0 && errno == ECONNRESET);
      };
      const auto startHelper = [&] {
        helper = Helper{.fd = ::accept(listener, nullptr, nullptr), .cookie = shown};
        TEST_CHECK(helper.fd >= 0);
        TEST_CHECK(helper.received() == userOf(chosen.at(shown)) + '\n' + shown + '\n');
        prompting = false;
        onRequest = false;
        answered = false;
      };
      const auto dropHelper = [&] {
        TEST_CHECK(released());
        ::close(helper.fd);
        helper.fd = -1;
        prompting = false;
      };
      const auto advance = [&] {
        if (!held && shown.empty() && !waiting.empty()) {
          shown = waiting.front();
          waiting.pop_front();
          startHelper();
        }
      };
      const auto finishShown = [&](const std::string& answer) {
        expected[shown] = answer;
        dropHelper();
        shown.clear();
        advance();
      };
      // Now and then in two pieces; what is left after the conversation ends reaches nobody.
      const auto say = [&](const std::string& text) {
        const int fd = helper.fd;
        const std::size_t cut = (rng() & 1U) != 0 ? text.size() : rng() % text.size();
        (void)::send(fd, text.data(), cut, MSG_NOSIGNAL);
        dispatch();
        if (cut < text.size()) {
          (void)::send(fd, text.data() + cut, text.size() - cut, MSG_NOSIGNAL);
          dispatch();
        }
      };

      agent->start();
      registers();
      roundTrip();

      for (int step = 0; step < 120; ++step) {
        switch (rng() % 16) {
        case 0:
        case 1: {
          const std::string cookie = "r" + std::to_string(++issued);
          proxy->callMethodAsync("BeginAuthentication")
              .onInterface(kAgentInterface)
              .withArguments(
                  "action." + cookie, "message " + cookie, std::string{}, std::map<std::string, std::string>{}, cookie,
                  identities
              )
              .uponReplyInvoke([&answers, cookie](std::optional<sdbus::Error> error) {
                TEST_CHECK(!answers.contains(cookie));
                answers[cookie] = error.has_value() ? std::string{error->getName()} : std::string{"ok"};
              });
          roundTrip();
          waiting.push_back(cookie);
          chosen[cookie] = self;
          advance();
          break;
        }
        case 2: {
          const std::string cookie = issued == 0 || rng() % 5 == 0
              ? std::string{"unknown"}
              : "r" + std::to_string(issued - static_cast<int>(rng() % static_cast<std::uint32_t>(std::min(issued, 4))));
          proxy->callMethodAsync("CancelAuthentication")
              .onInterface(kAgentInterface)
              .withArguments(cookie)
              .uponReplyInvoke([](std::optional<sdbus::Error> error) { TEST_CHECK(!error.has_value()); });
          roundTrip();
          if (cookie == shown) {
            finishShown(kCancelled);
          } else if (const auto it = std::ranges::find(waiting, cookie); it != waiting.end()) {
            expected[cookie] = kCancelled;
            waiting.erase(it);
          }
          break;
        }
        case 3:
          agent->cancelRequest();
          if (!shown.empty()) {
            finishShown(kCancelled);
          }
          break;
        case 4:
        case 5: {
          const std::string response = rng() % 3 == 0 ? "" : "password";
          const bool sends = prompting && (!response.empty() || onRequest);
          agent->submitResponse(response);
          if (sends) {
            TEST_CHECK(helper.received() == response + "\n");
            prompting = false;
            onRequest = false;
            answered = true;
          }
          break;
        }
        case 6: {
          const bool open = agent->faceConfirmPending();
          TEST_CHECK(!open || prompting);
          agent->confirmFace();
          if (open) {
            TEST_CHECK(helper.received() == "GAZE_CONFIRMED\n");
            prompting = false;
            answered = true;
          }
          break;
        }
        case 7: {
          const std::array<std::uint32_t, 3> uids{self, 0, 4242};
          const std::uint32_t uid = uids[rng() % uids.size()];
          agent->selectIdentity(uid);
          if (!shown.empty() && uid != chosen.at(shown) && (uid == self || uid == 0)) {
            chosen[shown] = uid;
            dropHelper();
            startHelper();
          }
          break;
        }
        case 8: {
          const bool hold = (rng() & 1U) != 0;
          agent->setHeld(hold);
          if (hold != held) {
            held = hold;
            if (held && !shown.empty()) {
              waiting.push_front(shown);
              dropHelper();
              shown.clear();
            }
            advance();
          }
          break;
        }
        case 9:
        case 10:
        case 11:
        case 12: {
          if (shown.empty()) {
            break;
          }
          const auto pick = rng() % 10;
          const std::string late = rng() % 3 == 0 ? "SUCCESS\n" : "";
          if (pick < 3 && !prompting) {
            // PAM asks one thing at a time.
            static constexpr std::array<const char*, 4> kPrompts{
                "PAM_PROMPT_ECHO_OFF Password: \n", "PAM_PROMPT_ECHO_ON Code: \n",
                "PAM_PROMPT_ECHO_OFF Password (Enter for face): \n", "PAM_PROMPT_ECHO_OFF GAZE_REQUIRE_CONFIRMATION\n"
            };
            auto which = rng() % kPrompts.size();
            // pam_gaze asks for no confirmation after its face-on-request prompt.
            if (which == 3 && onRequest) {
              which = 0;
            }
            say(kPrompts[which]);
            prompting = true;
            if (which != 3) {
              onRequest = which == 2;
            }
          } else if (pick < 5) {
            static constexpr std::array<const char*, 4> kInfos{
                "PAM_TEXT_INFO hello\n", "PAM_ERROR_MSG no\n", "PAM_TEXT_INFO GAZE_MSG_LOOK_CAMERA\n",
                "PAM_TEXT_INFO GAZE_REQUIRE_CONFIRMATION\n"
            };
            auto which = rng() % kInfos.size();
            if (which == 3 && onRequest) {
              which = 0;
            }
            say(kInfos[which]);
          } else if (pick == 5) {
            say("SUCCESS\n" + late);
            finishShown("ok");
          } else if (pick < 8) {
            say("FAILURE\n" + late);
            if (answered) {
              dropHelper();
              startHelper();
            } else {
              finishShown(kFailed);
            }
          } else if (pick == 8) {
            ::shutdown(helper.fd, SHUT_WR);
            dispatch();
            finishShown(kFailed);
          }
          break;
        }
        case 13:
          if (rng() % 3 == 0) {
            registrations.hold = (rng() & 1U) != 0;
            fake.releaseName(polkitd);
            fake.requestName(polkitd);
            ++generation;
            registered = false;
            registers();
            for (const std::string& cookie : waiting) {
              expected[cookie] = kCancelled;
            }
            waiting.clear();
            if (!shown.empty()) {
              expected[shown] = kCancelled;
              dropHelper();
              shown.clear();
            }
          }
          break;
        case 14:
          if (!registrations.held.empty()) {
            const std::size_t index = rng() % registrations.held.size();
            const bool ok = (rng() & 1U) != 0;
            if (ok) {
              registrations.held[index].returnResults();
            } else {
              registrations.held[index].returnError(sdbus::Error{sdbus::Error::Name{kFailed}, "busy"});
            }
            if (ok && heldGeneration[index] == generation) {
              registered = true;
              ++expectedReady;
            }
            registrations.held.erase(registrations.held.begin() + static_cast<std::ptrdiff_t>(index));
            heldGeneration.erase(heldGeneration.begin() + static_cast<std::ptrdiff_t>(index));
          }
          break;
        default:
          break;
        }
        roundTrip();
        TEST_CHECK(answers == expected);
        TEST_CHECK(agent->hasPendingRequest() == !shown.empty() && agent->pendingRequest().cookie == shown);
        TEST_CHECK(agent->isResponseRequired() == prompting);
        TEST_CHECK(agent->registered() == registered && ready == expectedReady);
        TEST_CHECK(shown.empty() || (helper.received().empty() && !released()));
        TEST_CHECK(::accept(listener, nullptr, nullptr) < 0);
      }

      // Every request left gets its one answer: each ended in turn, or all by the end of the agent.
      if (seed % 2 == 0) {
        agent->setHeld(false);
        held = false;
        advance();
        while (!shown.empty()) {
          agent->cancelRequest();
          finishShown(kCancelled);
        }
      } else {
        for (const std::string& cookie : waiting) {
          expected[cookie] = kCancelled;
        }
        waiting.clear();
        agent.reset();
        if (!shown.empty()) {
          expected[shown] = kCancelled;
          dropHelper();
          shown.clear();
        }
      }
      roundTrip();
      TEST_CHECK(answers == expected && answers.size() == static_cast<std::size_t>(issued));
      TEST_CHECK(::accept(listener, nullptr, nullptr) < 0);
      agent.reset();
      roundTrip();
    }
  }

} // namespace

extern "C" int __real_access(const char* path, int mode);
extern "C" int __wrap_access(const char* path, int mode) {
  return path == kHelperSocket ? 0 : __real_access(path, mode);
}
extern "C" int __real_connect(int fd, const sockaddr* address, socklen_t length);
extern "C" int __wrap_connect(int fd, const sockaddr* address, socklen_t length) {
  if (address->sa_family != AF_UNIX || reinterpret_cast<const sockaddr_un*>(address)->sun_path != kHelperSocket) {
    return __real_connect(fd, address, length);
  }
  sockaddr_un test{};
  test.sun_family = AF_UNIX;
  std::memcpy(test.sun_path, gTestSocket.c_str(), gTestSocket.size());
  return __real_connect(fd, reinterpret_cast<const sockaddr*>(&test), sizeof(test));
}

int main() {
  const auto* system = std::getenv("DBUS_SYSTEM_BUS_ADDRESS");
  const auto* session = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  TEST_CHECK(system && session && std::string_view(system) == session);

  const int listener = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path, gTestSocket.c_str(), gTestSocket.size());
  ::unlink(gTestSocket.c_str());
  TEST_CHECK(::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0);
  TEST_CHECK(::listen(listener, 8) == 0);

  const sdbus::ServiceName name{"org.freedesktop.PolicyKit1"};
  auto fake = sdbus::createSessionBusConnection();
  auto authority = sdbus::createObject(*fake, sdbus::ObjectPath{"/org/freedesktop/PolicyKit1/Authority"});
  std::string agentName;
  Registrations registrations;
  authority
      ->addVTable(
          sdbus::registerMethod("RegisterAuthenticationAgent")
              .implementedAs([&](sdbus::Result<>&& result, const Subject&, const std::string&, const std::string&) {
                agentName = authority->getCurrentlyProcessedMessage().getSender();
                ++registrations.calls;
                if (registrations.hold) {
                  registrations.held.push_back(std::move(result));
                } else {
                  result.returnResults();
                }
              }),
          sdbus::registerMethod("UnregisterAuthenticationAgent")
              .implementedAs([](const Subject&, const std::string&) {})
      )
      .forInterface("org.freedesktop.PolicyKit1.Authority");
  fake->requestName(name);

  SystemBus bus;
  auto agent = std::make_unique<PolkitAgent>(bus);
  // What the dialog is told: the cookie of the shown request, "" when one has ended.
  std::vector<std::string> shown;
  agent->setStateCallback([&] {
    const std::string cookie = agent->pendingRequest().cookie;
    if (shown.empty() || shown.back() != cookie) {
      shown.push_back(cookie);
    }
  });
  agent->start();

  const auto step = [&] {
    bus.processPendingEvents();
    while (fake->processPendingEvent()) {
    }
    if (agent != nullptr) {
      std::vector<pollfd> fds;
      agent->addPollFds(fds);
      ::poll(fds.data(), fds.size(), 0);
      agent->dispatch(fds, 0);
    }
  };
  const auto pump = [&](auto ready) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready()) { // once per turn: some take what they wait for
      TEST_CHECK(std::chrono::steady_clock::now() < end);
      step();
      std::this_thread::sleep_for(1ms);
    }
  };
  // Long enough for every message on the way to arrive; for what must not happen.
  const auto settle = [&] {
    for (int i = 0; i < 50; ++i) {
      step();
      std::this_thread::sleep_for(1ms);
    }
  };
  pump([&] { return agent->registered(); });

  // The end of each request as polkitd sees it: "" success, else the error name.
  std::map<std::string, std::string> ended;
  auto agentProxy = sdbus::createProxy(
      *fake, sdbus::ServiceName{agentName}, sdbus::ObjectPath{"/org/andromeda/PolkitAuthenticationAgent"}
  );
  const auto begin = [&](const std::string& cookie) {
    const std::map<std::string, sdbus::Variant> self{{"uid", sdbus::Variant{static_cast<std::uint32_t>(::getuid())}}};
    const std::vector<Subject> identities{Subject{"unix-user", self}};
    agentProxy->callMethodAsync("BeginAuthentication")
        .onInterface(kAgentInterface)
        .withArguments(
            "action." + cookie, "message " + cookie, std::string{}, std::map<std::string, std::string>{}, cookie,
            identities
        )
        .uponReplyInvoke([&ended, cookie](std::optional<sdbus::Error> error) {
          ended[cookie] = error.has_value() ? std::string{error->getName()} : std::string{};
        });
  };
  // The next helper the agent starts, once it has sent its user and cookie.
  const auto nextHelper = [&] {
    Helper helper;
    pump([&] { return (helper.fd = ::accept(listener, nullptr, nullptr)) >= 0; });
    std::string hello;
    pump([&] {
      hello += helper.received();
      return hello.size() > 1 && hello.find('\n') != hello.size() - 1 && hello.ends_with('\n');
    });
    helper.cookie = hello.substr(hello.find('\n') + 1);
    helper.cookie.pop_back();
    return helper;
  };
  const auto noHelper = [&] { return ::accept(listener, nullptr, nullptr) < 0; };
  const auto prompt = [&](const Helper& helper) {
    helper.say("PAM_PROMPT_ECHO_OFF Password: ");
    pump([&] { return agent->isResponseRequired(); });
  };

  // Behind the lock screen no request has a helper, which could take a finger meant for the lock; the shown one starts
  // again after the unlock, and one that came meanwhile follows it.
  begin("l");
  Helper beforeLock = nextHelper();
  prompt(beforeLock);
  agent->setHeld(true);
  begin("m");
  settle();
  TEST_CHECK(beforeLock.closed() && noHelper() && !agent->hasPendingRequest() && ended.empty());
  agent->setHeld(false);
  for (const std::string cookie : {"l", "m"}) {
    const Helper after = nextHelper();
    TEST_CHECK(after.cookie == cookie);
    prompt(after);
    after.say("SUCCESS");
    pump([&] { return ended.contains(cookie); });
    TEST_CHECK(ended[cookie].empty());
  }
  ended.clear();
  shown.clear();

  // A second and a third request wait: the first keeps its helper, and only it gets the answer.
  begin("a");
  Helper a = nextHelper();
  TEST_CHECK(a.cookie == "a");
  prompt(a);
  begin("b");
  begin("c");
  settle();
  TEST_CHECK(agent->pendingRequest().cookie == "a" && agent->isResponseRequired() && !a.closed());
  TEST_CHECK(ended.empty() && noHelper());
  agent->submitResponse("for a");
  settle();
  TEST_CHECK(a.received() == "for a\n");

  // A wrong password asks again for the same request.
  a.say("FAILURE");
  Helper retry = nextHelper();
  TEST_CHECK(retry.cookie == "a" && agent->pendingRequest().cookie == "a");
  prompt(retry);
  agent->submitResponse("for a again");
  settle();
  TEST_CHECK(retry.received() == "for a again\n");
  retry.say("SUCCESS");

  // The dialog hears that a ended before b is shown, and b starts with nothing answered.
  Helper b = nextHelper();
  TEST_CHECK(b.cookie == "b" && agent->pendingRequest().cookie == "b" && !agent->isResponseRequired());
  TEST_CHECK(agent->supplementaryMessage().empty() && agent->faceState() == PolkitFaceState::None);
  pump([&] { return ended.contains("a"); });
  TEST_CHECK(ended.at("a").empty() && ended.size() == 1);
  TEST_CHECK((shown == std::vector<std::string>{"a", "", "b"}));
  agent->submitResponse("too early");
  settle();
  TEST_CHECK(b.received().empty());

  // Cancel ends the shown request only.
  prompt(b);
  agent->cancelRequest();
  Helper c = nextHelper();
  TEST_CHECK(c.cookie == "c" && b.closed());
  pump([&] { return ended.contains("b"); });
  TEST_CHECK(ended.at("b") == kCancelled && !ended.contains("c"));

  // polkitd withdraws one that waits: it is never shown, and the others are left alone.
  begin("d");
  begin("e");
  settle();
  agentProxy->callMethodAsync("CancelAuthentication")
      .onInterface(kAgentInterface)
      .withArguments(std::string{"d"})
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { TEST_CHECK(!error.has_value()); });
  pump([&] { return ended.contains("d"); });
  TEST_CHECK(ended.at("d") == kCancelled && agent->pendingRequest().cookie == "c" && !c.closed());
  prompt(c);
  c.say("SUCCESS");
  Helper e = nextHelper();
  TEST_CHECK(e.cookie == "e");

  // A polkitd that leaves takes every request with it.
  begin("f");
  settle();
  fake->releaseName(name);
  pump([&] { return !agent->hasPendingRequest() && ended.contains("e") && ended.contains("f"); });
  TEST_CHECK(e.closed() && ended.at("e") == kCancelled && ended.at("f") == kCancelled && noHelper());

  // So does the end of the agent.
  fake->requestName(name);
  pump([&] { return agent->registered(); });
  begin("g");
  Helper g = nextHelper();
  TEST_CHECK(g.cookie == "g");
  begin("h");
  settle();
  agent.reset();
  pump([&] { return ended.contains("g") && ended.contains("h"); });
  TEST_CHECK(ended.at("g") == kCancelled && ended.at("h") == kCancelled && noHelper());

  randomOrder(bus, *fake, name, registrations, listener);

  ::unlink(gTestSocket.c_str());
}
