// Exercise ordinary FileChooser calls over a private session bus with a minimal portal frontend.
#include "app/file_chooser.h"
#include "core/deferred_call.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

namespace {
  using Options = std::map<std::string, sdbus::Variant>;
  constexpr auto kChooser = "org.freedesktop.portal.FileChooser";
  constexpr auto kRequest = "org.freedesktop.portal.Request";
  constexpr auto kRequestRoot = "/org/freedesktop/portal/desktop/request/";
  const sdbus::ObjectPath kAlternate{std::string(kRequestRoot) + "stub/reassigned"};

  void response(sdbus::IObject& object, const std::string& uri) {
    const Options info{{"uris", sdbus::Variant(std::vector<std::string>{uri})}};
    object.emitSignal("Response").onInterface(kRequest).withArguments(std::uint32_t{0}, info);
  }

  void pump(SessionBus& bus) {
    bus.processPendingEvents();
    for (auto& call : DeferredCall::takePending())
      call();
  }
} // namespace

int main() {
  using namespace std::chrono_literals;
  auto server = sdbus::createSessionBusConnection(sdbus::ServiceName{busname::kPortalFrontend});
  auto object = sdbus::createObject(*server, sdbus::ObjectPath{"/org/freedesktop/portal/desktop"});
  auto alternate = sdbus::createObject(*server, kAlternate);
  object->addVTable(sdbus::registerMethod("OpenFile").implementedAs(
      [&](std::string, const std::string& title, const Options& options) -> sdbus::ObjectPath {
        if (title == "alternate")
          return kAlternate;
        std::string sender = server->getCurrentlyProcessedMessage().getSender();
        sender.erase(0, 1);
        std::ranges::replace(sender, '.', '_');
        const auto token = options.at("handle_token").get<std::string>();
        const sdbus::ObjectPath expected{std::string(kRequestRoot) + sender + '/' + token};
        auto request = sdbus::createObject(*server, expected);
        response(*request, "file:///tmp/first-fixture.txt"); // intentionally before the method reply
        return expected;
      })).forInterface(kChooser);
  server->enterEventLoopAsync();

  SessionBus bus;
  desk::FileChooser chooser(&bus);
  std::vector<std::string> first;
  std::vector<std::string> second;
  chooser.openFile("", "first", [&](const std::optional<std::filesystem::path>& path) {
    first.push_back(path ? path->string() : "no first path");
  });
  chooser.openFile("", "alternate", [&](const std::optional<std::filesystem::path>& path) {
    second.push_back(path ? path->string() : "no alternate path");
  });
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while ((first.empty() || second.empty()) && std::chrono::steady_clock::now() < deadline) {
    pump(bus);
    response(*alternate, "file:///tmp/second-fixture.txt");
    std::this_thread::sleep_for(5ms);
  }
  // Queued repeated responses must not call either continuation twice.
  for (int i = 0; i < 4; ++i)
    pump(bus);
  server->leaveEventLoop();
  if (first != std::vector<std::string>{"/tmp/first-fixture.txt"} ||
      second != std::vector<std::string>{"/tmp/second-fixture.txt"}) {
    std::cerr << "file_chooser_test: each distinct request should get its own result once\n";
    return 1;
  }
  std::cout << "file_chooser_test: ok\n";
}
