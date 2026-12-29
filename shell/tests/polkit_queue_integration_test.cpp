// Two administrator requests at once: the agent shows one after the other, and an answer reaches only the helper of
// the request that is shown. polkitd is a fake on the test bus; the helper's socket is one this test listens on.
#include "dbus/polkit/polkit_agent.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <poll.h>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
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
  authority
      ->addVTable(
          sdbus::registerMethod("RegisterAuthenticationAgent")
              .implementedAs([&](const Subject&, const std::string&, const std::string&) {
                agentName = authority->getCurrentlyProcessedMessage().getSender();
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

  ::unlink(gTestSocket.c_str());
}
