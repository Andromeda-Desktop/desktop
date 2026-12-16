#include "../src/preview_service.h"

#include "dbus/preview/quick_look_client.h"
#include "dbus/session_bus.h"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
  const sdbus::ServiceName kService{"org.gnome.NautilusPreviewer"};
  const sdbus::ObjectPath kPath{"/org/gnome/NautilusPreviewer"};
  const sdbus::InterfaceName kLegacy{"org.gnome.NautilusPreviewer2"};
  const sdbus::InterfaceName kPreview{"dev.andromeda.Preview1"};
  const std::string kUri{"file:///sample.pdf"};

  void check(bool ok, const char* message) {
    if (!ok) {
      std::cerr << message << '\n';
      std::exit(1);
    }
  }

  struct Client {
    QuickLookClient quick;
    int closed = 0;
    std::vector<int> steps;

    explicit Client(SessionBus& bus) : quick(bus) {
      quick.setOnClosed([this] { ++closed; });
      quick.setOnSelection([this](std::int32_t step, std::uint64_t) { steps.push_back(step); });
    }
  };
} // namespace

int main() {
  using namespace std::chrono_literals;
  SessionBus server;
  SessionBus client;
  SessionBus other;
  SessionBus replacement;
  const auto waitFor = [&](auto done) {
    const auto end = std::chrono::steady_clock::now() + 2s;
    do {
      server.processPendingEvents();
      client.processPendingEvents();
      other.processPendingEvents();
      replacement.processPendingEvents();
      if (done()) {
        return true;
      }
      std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < end);
    return false;
  };
  // A reply from the previewer's connection is a barrier for prior signals to this destination.
  auto wire = sdbus::createProxy(client.connection(), kService, kPath);
  auto remote = sdbus::createProxy(other.connection(), kService, kPath);
  const auto barrier = [&] {
    int replies = 0;
    for (auto* proxy : {wire.get(), remote.get()}) {
      proxy->callMethodAsync("Ping").onInterface(sdbus::InterfaceName{"org.freedesktop.DBus.Peer"})
          .uponReplyInvoke([&](std::optional<sdbus::Error> error) {
            check(!error, "Peer.Ping failed");
            ++replies;
          });
    }
    check(waitFor([&] { return replies == 2; }), "waiting for bus barrier");
  };

  int opens = 0;
  int localCloses = 0;
  std::string visible;
  std::uint32_t position = 0;
  std::uint32_t length = 0;
  {
    preview::PreviewService* live = nullptr;
    const auto close = [&] {
      visible.clear();
      ++localCloses;
      live->emitClosed();
    };
    preview::PreviewService service(
        server.connection(),
        {.localPath = [](const std::string& uri) { return uri.starts_with("file://") ? uri.substr(7) : ""; },
         .showFile = [&](const std::string& path, const std::string&, bool toggle,
                         std::uint32_t index, std::uint32_t total) {
           // Stand-in for PreviewWindow::show's same-file decision and synchronous close.
           if (toggle && visible == path) {
             close();
             return;
           }
           visible = path;
           position = index;
           length = total;
           ++opens;
         },
         .close = close});
    live = &service;
    check(service.start(), "service did not start");

    // Two Files windows share a SessionBus. Same path in B replaces A's request, never toggles it closed.
    Client filesA(client), filesB(client);
    check(filesA.quick.show(kUri, "parent-a", true, 3, 23), "Files A show not sent");
    check(waitFor([&] { return opens == 1; }) && position == 3 && length == 23, "position lost");
    for (int code : {4, 2, 0, 1, 6, -1, 5, 3}) {
      service.emitSelectionEvent(code);
    }
    barrier();
    check(filesA.steps == std::vector<int>{-1, -1, 1, 1} && filesB.steps.empty(), "arrow misdelivery");
    check(filesB.quick.show(kUri, "parent-b", true), "Files B show not sent");
    check(waitFor([&] { return opens == 2 && filesA.closed == 1; }), "same file for B closed the window or lost A's close");
    filesA.quick.close();
    service.emitSelectionEvent(5);
    barrier();
    check(filesA.steps.size() == 4 && filesB.steps == std::vector<int>{1} && !visible.empty(),
          "non-owner close or arrow affected B");
    check(filesB.quick.show(kUri, "parent-b", true), "Files B repeat not sent");
    // This event belongs to the preceding show, even though it comes from the same preview service.
    service.emitSelectionEvent(5);
    barrier();
    check(filesB.steps == std::vector<int>{1}, "an older request moved B's selection after the new show");
    check(waitFor([&] { return localCloses == 1 && filesB.closed == 1; }) && visible.empty(),
          "same-owner same-file toggle did not close");

    // Launcher and Shelf are both parentless and share the shell bus. Distinct client instances still separate them.
    Client launcher(client), shelf(client);
    check(launcher.quick.show(kUri, "", true), "Launcher show not sent");
    check(waitFor([&] { return opens == 3; }), "Launcher did not open");
    check(shelf.quick.show(kUri, "", true), "Shelf show not sent");
    check(waitFor([&] { return opens == 4 && launcher.closed == 1; }), "Shelf replaced a file by toggling it closed");
    service.emitSelectionEvent(4);
    barrier();
    check(launcher.steps.empty() && shelf.steps == std::vector<int>{-1}, "parentless events crossed clients");
    shelf.quick.close();
    check(waitFor([&] { return localCloses == 2; }) && visible.empty(), "owner CloseFor did not close");

    // Exercise exact D-Bus identity and serial, not just the client-side filter.
    int stale = 0;
    const auto showFor = [&](sdbus::IProxy& proxy, std::uint64_t requester, std::uint64_t serial,
                             std::uint64_t previous = 0, bool reject = false) {
      proxy.callMethodAsync("ShowFileFor").onInterface(kPreview)
          .withArguments(kUri, std::string{}, false, std::uint32_t{0}, std::uint32_t{0}, requester, serial, previous)
          .uponReplyInvoke([&, reject](std::optional<sdbus::Error> error) {
            if (reject) {
              check(error && error->getName() == "dev.andromeda.Preview1.StaleRequest", "older selection was not rejected");
              ++stale;
            } else {
              check(!error, "raw show failed");
            }
          });
    };
    const auto closeFor = [&](sdbus::IProxy& proxy, std::uint64_t requester, std::uint64_t serial) {
      proxy.callMethodAsync("CloseFor").onInterface(kPreview)
          .withArguments(requester, serial)
          .uponReplyInvoke([](std::optional<sdbus::Error> error) { check(!error, "raw close failed"); });
    };
    showFor(*wire, 42, 1);
    check(waitFor([&] { return opens == 5; }), "raw owner did not open");
    showFor(*wire, 42, 2, 1);
    check(waitFor([&] { return opens == 6; }), "owner's selection continuation did not open");
    showFor(*wire, 42, 3, 1, true);
    showFor(*remote, 42, 3, 2, true);
    check(waitFor([&] { return stale == 2; }) && opens == 6, "stale selection took ownership");
    closeFor(*wire, 42, 1);
    closeFor(*remote, 42, 2);
    barrier();
    check(localCloses == 2 && !visible.empty(), "wrong serial or bus peer closed the new request");
    closeFor(*wire, 42, 2);
    check(waitFor([&] { return localCloses == 3; }) && visible.empty(), "raw owner did not close");

    // Legacy API keeps its original signatures and signals, scoped to the peer that opened it.
    int arrowsA = 0, arrowsB = 0, closedA = 0;
    wire->uponSignal("SelectionEvent").onInterface(kLegacy).call([&](std::int32_t) { ++arrowsA; });
    remote->uponSignal("SelectionEvent").onInterface(kLegacy).call([&](std::int32_t) { ++arrowsB; });
    wire->uponSignal("Closed").onInterface(kPreview).call([&] { ++closedA; });
    wire->callMethodAsync("ShowFileAt").onInterface(kPreview)
        .withArguments(kUri, std::string{"legacy"}, true, std::uint32_t{7}, std::uint32_t{8})
        .uponReplyInvoke([](std::optional<sdbus::Error> error) { check(!error, "legacy show failed"); });
    check(waitFor([&] { return opens == 7; }) && position == 7 && length == 8, "legacy position lost");
    service.emitSelectionEvent(5);
    remote->callMethodAsync("Close").onInterface(kLegacy)
        .uponReplyInvoke([](std::optional<sdbus::Error> error) { check(!error, "legacy close failed"); });
    barrier();
    check(arrowsA == 1 && arrowsB == 0 && localCloses == 3 && !visible.empty(), "legacy events crossed bus peers");
    wire->callMethodAsync("Close").onInterface(kLegacy)
        .uponReplyInvoke([](std::optional<sdbus::Error> error) { check(!error, "legacy owner close failed"); });
    check(waitFor([&] { return localCloses == 4 && closedA == 1; }), "legacy caller did not receive close");
    auto owner = std::make_unique<Client>(client);
    check(owner->quick.show(kUri, "parent-owned", true), "teardown show not sent");
    check(waitFor([&] { return opens == 8; }), "teardown request did not open");
    owner.reset();
    check(waitFor([&] { return localCloses == 5; }) && visible.empty(), "destroying the scoped caller left the preview open");
    wire.reset();
    remote.reset();
  }

  // New client + true Sushi-style service: fallback opens, but never sends an unsafe toggle/global close.
  bool fallbackToggle = true;
  auto sushi = sdbus::createObject(server.connection(), kPath);
  sushi->addVTable(
      sdbus::registerMethod("ShowFile").implementedAs([&](const std::string&, const std::string&, bool toggle) {
        fallbackToggle = toggle;
        ++opens;
      }),
      sdbus::registerMethod("Close").implementedAs([&] { ++localCloses; }),
      sdbus::registerSignal("SelectionEvent").withParameters<std::int32_t>("direction")
  ).forInterface(kLegacy);
  server.connection().requestName(kService);
  Client legacy(client);
  check(legacy.quick.show(kUri, "parent", true, 2, 13) && waitFor([&] { return opens == 9; }) && !fallbackToggle,
        "safe fallback did not open file");
  sushi->emitSignal("SelectionEvent").onInterface(kLegacy).withArguments(std::int32_t{4});
  legacy.quick.close();
  wire = sdbus::createProxy(client.connection(), kService, kPath);
  remote = sdbus::createProxy(other.connection(), kService, kPath);
  barrier();
  check(legacy.steps.empty() && localCloses == 5, "fallback used global close or navigation");

  // Queue an error from the old provider, then replace its well-known name before the client handles it.
  // The delayed downgrade must not send a legacy ShowFileAt/ShowFile to the newly started Preview.
  int errorsSent = 0;
  sushi->addVTable(sdbus::registerMethod("ShowFileFor").implementedAs(
      [&](const std::string&, const std::string&, bool, std::uint32_t, std::uint32_t,
          std::uint64_t, std::uint64_t, std::uint64_t) {
        ++errorsSent;
        throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.DBus.Error.UnknownMethod"}, "old provider");
      }
  )).forInterface(kPreview);
  Client restarting(client);
  check(restarting.quick.show(kUri, "old-provider", true, 1, 2), "restart fixture show not sent");
  for (int i = 0; i < 1000 && errorsSent == 0; ++i) {
    server.processPendingEvents();
    std::this_thread::sleep_for(1ms);
  }
  check(errorsSent == 1, "old provider did not queue the unsupported reply");
  sushi.reset();
  server.connection().releaseName(kService);
  int unexpected = 0;
  auto newService = sdbus::createObject(replacement.connection(), kPath);
  newService->addVTable(sdbus::registerMethod("ShowFileAt").implementedAs(
      [&](const std::string&, const std::string&, bool, std::uint32_t, std::uint32_t) { ++unexpected; }
  )).forInterface(kPreview);
  replacement.connection().requestName(kService);
  check(waitFor([&] { return restarting.closed != 0 || unexpected != 0; })
      && restarting.closed == 1 && unexpected == 0, "late fallback reached the replacement provider");
}
