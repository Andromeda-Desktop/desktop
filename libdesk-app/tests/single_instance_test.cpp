// Runs under dbus-run-session (meson.build): a private session bus.
#include "app/single_instance.h"
#include "dbus/session_bus.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <print>
#include <thread>

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "single_instance_test: {}", what);
      ++g_failures;
    }
  }

  template <typename F> bool waitFor(F done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      if (std::chrono::steady_clock::now() > until) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
  }
} // namespace

int main() {
  constexpr const char* kId = "dev.andromeda.SingleInstanceTest";
  expect(SingleInstance::objectPathFor("dev.andromeda.My-App") == "/dev/andromeda/My_App", "app id maps to a path");

  std::mutex lock;
  std::vector<std::string> opened;
  std::string openToken;
  std::atomic<int> activations = 0;
  std::atomic<int> actions = 0;
  std::atomic<bool> quitting = false;

  SessionBus primaryBus;
  SingleInstance primary(&primaryBus, kId);
  const auto role = primary.claim(
      {}, {
              .activate = [&](const std::string&) { ++activations; },
              .open =
                  [&](const std::vector<std::string>& uris, const std::string& token) {
                    const std::scoped_lock guard(lock);
                    opened = uris;
                    openToken = token;
                  },
              .action = [&](const auto&, const auto&, const auto&) { ++actions; },
              .quitting = [&] { return quitting.load(); },
          }
  );
  expect(role == SingleInstance::Role::Primary, "the first claim owns the name");
  // The primary answers on its own thread, as its app loop would, while the second launch blocks in its call.
  primaryBus.connection().enterEventLoopAsync();

  {
    SessionBus serviceBus;
    SingleInstance service(&serviceBus, kId);
    expect(service.claim({}, {}, {}, true) == SingleInstance::Role::AlreadyRunning, "service start finds the owner");
    expect(activations == 0, "a second service start must not synthesize Activate on the owner");
  }
  ::setenv("XDG_ACTIVATION_TOKEN", "token-42", 1);
  {
    SessionBus secondBus;
    SingleInstance second(&secondBus, kId);
    expect(second.claim({"file:///tmp/a.txt", "file:///tmp/b.txt"}, {}) == SingleInstance::Role::Forwarded,
           "a second claim with files is forwarded");
  }
  expect(waitFor([&] {
           const std::scoped_lock guard(lock);
           return opened.size() == 2;
         }),
         "the primary receives Open");
  {
    const std::scoped_lock guard(lock);
    expect(opened.size() == 2 && opened[0] == "file:///tmp/a.txt", "Open carries the files in order");
    expect(openToken == "token-42", "Open carries the launch activation token");
  }
  {
    SessionBus thirdBus;
    SingleInstance third(&thirdBus, kId);
    expect(third.claim({}, {}) == SingleInstance::Role::Forwarded, "a second claim without files is forwarded");
  }
  expect(waitFor([&] { return activations.load() == 1; }), "the primary receives Activate");
  {
    SessionBus earlyBus;
    SingleInstance early(&earlyBus, kId);
    expect(early.forwardIfRunning({}, {}), "a launch before the app is built forwards to the running app");
  }
  expect(waitFor([&] { return activations.load() == 2; }), "the primary receives the early Activate");
  {
    constexpr const char* kOther = "dev.andromeda.SingleInstanceTest.NotRunning";
    SessionBus probeBus;
    expect(!SingleInstance(&probeBus, kOther).forwardIfRunning({}, {}), "no running app: nothing is forwarded");
    SessionBus ownerBus;
    expect(SingleInstance(&ownerBus, kOther).claim({}, {}) == SingleInstance::Role::Primary,
           "the early check leaves the name free for the app's own claim");
  }

  expect(SingleInstance(nullptr, kId).claim({}, {}) == SingleInstance::Role::Alone, "no bus runs alone");

  // Exercise the method boundary directly: this is not an assertion that a later poll source runs after quit.
  quitting = true;
  {
    SessionBus sender;
    SingleInstance late(&sender, kId);
    expect(!late.forwardIfRunning({}, {}), "a quitting owner does not acknowledge Activate");
    expect(!late.forwardIfRunning({"file:///tmp/late"}, {}), "a quitting owner does not acknowledge Open");
    expect(!late.forwardIfRunning({}, "new-window"), "a quitting owner does not acknowledge ActivateAction");
    auto proxy = sdbus::createProxy(sender.connection(), sdbus::ServiceName{kId},
                                    sdbus::ObjectPath{SingleInstance::objectPathFor(kId)});
    bool rejected = false;
    try {
      proxy->callMethod("Activate").onInterface("org.freedesktop.Application")
          .withArguments(std::map<std::string, sdbus::Variant>{});
    } catch (const sdbus::Error& e) {
      rejected = e.getName() == "dev.andromeda.Application.Quitting";
    }
    expect(rejected, "explicit rejection is distinguishable from transport failure");
    const std::scoped_lock guard(lock);
    expect(activations == 2 && actions == 0 && opened.size() == 2, "rejected requests were not adopted");
  }
  primaryBus.connection().leaveEventLoop();
  return g_failures == 0 ? 0 : 1;
}
