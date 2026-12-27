// Two independent FileChooser objects on one app connection. The test bus
// has no activation directories; only this in-process portal can reply.
#include "app/file_chooser.h"
#include "core/deferred_call.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <print>
#include <string>
#include <thread>
#include <vector>

int main() {
  using namespace std::chrono_literals;
  using Options = std::map<std::string, sdbus::Variant>;
  using Replies = std::vector<std::optional<std::filesystem::path>>;
  SessionBus service{sdbus::ServiceName{busname::kPortalFrontend}};
  SessionBus app;
  std::string sender = app.connection().getUniqueName().substr(1);
  std::ranges::replace(sender, '.', '_');
  std::vector<sdbus::ObjectPath> requests;
  auto portal = sdbus::createObject(service.connection(), sdbus::ObjectPath{"/org/freedesktop/portal/desktop"});
  portal->addVTable(sdbus::registerMethod("OpenFile").implementedAs(
      [&](const std::string&, const std::string&, const Options& options) {
        const auto token = options.at("handle_token").get<std::string>();
        requests.emplace_back("/org/freedesktop/portal/desktop/request/" + sender + "/" + token);
        return requests.back();
      })).forInterface("org.freedesktop.portal.FileChooser");
  const auto respond = [&](std::size_t index, std::uint32_t status, const std::string& uri) {
    auto request = sdbus::createObject(service.connection(), requests.at(index));
    Options results{{"uris", sdbus::Variant(std::vector<std::string>{uri})}};
    request->emitSignal("Response").onInterface("org.freedesktop.portal.Request").withArguments(status, results);
  };
  const auto pump = [&](auto done) {
    const auto until = std::chrono::steady_clock::now() + 3s;
    while (!done() && std::chrono::steady_clock::now() < until) {
      service.processPendingEvents();
      app.processPendingEvents();
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
      std::this_thread::sleep_for(2ms);
    }
    return done();
  };

  desk::FileChooser a(&app), b(&app);
  Replies first, second;
  const auto left = [&](auto path) { first.push_back(path); };
  const auto right = [&](auto path) { second.push_back(path); };
  a.openFile("", "first", left);
  b.openFile("", "second", right);
  if (!pump([&] { return requests.size() == 2; })) {
    return 1;
  }
  respond(1, 0, "file:///second");
  if (!pump([&] { return !second.empty(); }) || !first.empty() || second != Replies{"/second"} || requests[0] == requests[1]) {
    std::println(stderr, "file_chooser: second response delivered to {} first and {} second callbacks", first.size(), second.size());
    return 1;
  }
  respond(0, 0, "file:///first");
  if (!pump([&] { return !first.empty(); }) || first != Replies{"/first"} || second.size() != 1) {
    return 1;
  }

  a.openFile("", "earlier", left);
  b.openFile("", "cancel", right);
  a.openFile("", "current", left);
  if (!pump([&] { return requests.size() == 5; })) {
    return 1;
  }
  respond(2, 0, "file:///stale");
  respond(3, 1, "file:///cancelled");
  respond(4, 0, "file:///current");
  // The newest request wins within one chooser: a's superseded "earlier" is cancelled and its reply dropped.
  if (!pump([&] { return first.size() >= 3 && second.size() >= 2; })
      || first != Replies{"/first", std::nullopt, "/current"} || second != Replies{"/second", std::nullopt}) {
    std::println(stderr, "file_chooser: a result crossed windows or a request was dropped");
    return 1;
  }
  return 0;
}
