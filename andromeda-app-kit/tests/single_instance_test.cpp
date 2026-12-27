// Runs under dbus-run-session (meson.build): a private session bus.
#include "app/app_services.h"
#include "app/single_instance.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"

#include <atomic>
#include <map>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <print>
#include <string_view>
#include <thread>
#include <tuple>

namespace {
  constexpr auto kOpenService = "dev.andromeda.DocumentOpenTest";
  constexpr auto kOpenPath = "/dev/andromeda/DocumentOpenTest";
  constexpr auto kAppInterface = "org.freedesktop.Application";
  constexpr auto kProbeInterface = "dev.andromeda.DocumentOpenTest.Probe";
  using PlatformData = std::map<std::string, sdbus::Variant>;
  using Snapshot = std::tuple<std::vector<std::string>, std::string, unsigned, unsigned>;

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
  int serveDocumentOpen() {
    SessionBus bus;
    SingleInstance instance(&bus, kOpenService);
    std::mutex lock;
    Snapshot snapshot;
    std::atomic<bool> done = false;
    if (instance.claim({}, {
                            .activate = [&](const std::string&) {
                              const std::scoped_lock guard(lock);
                              ++std::get<3>(snapshot);
                            },
                            .open = [&](const std::vector<std::string>& uris, const std::string& token) {
                              const std::scoped_lock guard(lock);
                              std::get<0>(snapshot) = uris;
                              std::get<1>(snapshot) = token;
                              ++std::get<2>(snapshot);
                            },
                        }) != SingleInstance::Role::Primary) {
      return 1;
    }
    auto probe = sdbus::createObject(bus.connection(), sdbus::ObjectPath{kOpenPath});
    probe->addVTable(
             sdbus::registerMethod("Snapshot").implementedAs([&] {
               const std::scoped_lock guard(lock);
               return snapshot;
             }),
             sdbus::registerMethod("Finish").implementedAs([&] { done = true; })
    ).forInterface(kProbeInterface);
    bus.connection().enterEventLoopAsync();
    const bool finished = waitFor([&] { return done.load(); });
    bus.connection().leaveEventLoop();
    return finished ? 0 : 1;
  }

  int exerciseDocumentOpen() {
    SessionBus bus;
    auto daemon = sdbus::createProxy(
        bus.connection(), sdbus::ServiceName{busname::kDaemon}, sdbus::ObjectPath{busname::kDaemonPath}
    );
    bool owned = true;
    daemon->callMethod("NameHasOwner").onInterface(busname::kDaemon).withArguments(kOpenService)
        .storeResultsTo(owned);
    expect(!owned, "the selected service is not running before the first Open");
    auto selected = sdbus::createProxy(
        bus.connection(), sdbus::ServiceName{kOpenService}, sdbus::ObjectPath{kOpenPath}
    );
    const auto open = [&](const std::vector<std::string>& uris, const PlatformData& data) {
      selected->callMethod("Open").onInterface(kAppInterface).withTimeout(std::chrono::seconds(5))
          .withArguments(uris, data);
      Snapshot observed;
      selected->callMethod("Snapshot").onInterface(kProbeInterface)
          .storeResultsTo(std::get<0>(observed), std::get<1>(observed), std::get<2>(observed), std::get<3>(observed));
      return observed;
    };

    const std::vector<std::string> cold{"file:///tmp/a%20name.mp4", "file:///tmp/%E2%82%AC.pdf", "https://example.invalid/a?x=%26"};
    expect(open(cold, {{"activation-token", sdbus::Variant{std::string("startup-only")}},
                       {"desktop-startup-id", sdbus::Variant{std::string("legacy")}}})
               == Snapshot{cold, "startup-only", 1, 0},
           "cold standard Open starts the exact service and sends one ordered batch, not Activate");
    const std::vector<std::string> warm{"file:///tmp/warm%3Bname.mp4"};
    expect(open(warm, {}) == Snapshot{warm, "", 2, 0},
           "warm Open does not inherit a previous request's token");
    expect(open(warm, {{"activation-token", sdbus::Variant{42U}},
                       {"desktop-startup-id", sdbus::Variant{std::string("legacy")}}})
               == Snapshot{warm, "legacy", 3, 0},
           "malformed token falls back to a valid startup-id without dropping the file");
    expect(open(warm, {{"activation-token", sdbus::Variant{42U}}}) == Snapshot{warm, "", 4, 0},
           "malformed token alone confers nothing and Open still delivers once");
    selected->callMethod("Finish").onInterface(kProbeInterface);
    if (g_failures == 0) {
      std::println("PASS standard document Open: cold activation, warm batches and malformed/absent platform data");
    }
    return g_failures == 0 ? 0 : 1;
  }
} // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--document-open-service") {
    return serveDocumentOpen();
  }
  if (argc == 2 && std::string_view(argv[1]) == "--document-open-client") {
    return exerciseDocumentOpen();
  }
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

  const std::string url = "http://127.0.0.1:41000/0123456789abcdef/clip%20one.mp4";
  {
    const auto services = createAppServices("dev.andromeda.OpenWithCaller", "caller", false, {});
    services->openWith(kId, url);
    expect(waitFor([&] {
             services->processPendingEvents();
             const std::scoped_lock guard(lock);
             return opened.size() == 1 && opened.front() == url;
           }),
           "openWith delivers the URL to the named app's Open, unchanged");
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
    expect(activations == 2 && actions == 0 && opened == std::vector<std::string>{url},"rejected requests were not adopted");
  }
  primaryBus.connection().leaveEventLoop();
  return g_failures == 0 ? 0 : 1;
}
