#include "../src/preview_service.h"

#include "dbus/preview/quick_look_client.h"
#include "dbus/session_bus.h"

#include <cassert>
#include <chrono>
#include <thread>
#include <vector>

int main() {
  using namespace std::chrono_literals;
  SessionBus server;
  SessionBus client;
  const auto waitFor = [&](auto done) {
    const auto end = std::chrono::steady_clock::now() + 2s;
    do {
      server.processPendingEvents();
      client.processPendingEvents();
      if (done()) {
        return true;
      }
      std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < end);
    return false;
  };
  int calls = 0;
  bool closed = false;
  std::uint32_t position = 0;
  std::uint32_t length = 0;
  std::vector<int> steps;
  {
    preview::PreviewService service(
        server.connection(),
        {.showFile = [&](const std::string& uri, const std::string& handle, bool toggle,
                         std::uint32_t index, std::uint32_t total) {
           assert(uri == "file:///sample.pdf" && handle == "parent" && !toggle);
           position = index;
           length = total;
           ++calls;
         },
         .close = [] {}});
    if (!service.start()) {
      return 1;
    }
    QuickLookClient quick(client);
    quick.setOnClosed([&] { closed = true; });
    quick.setOnSelection([&](std::int32_t step) { steps.push_back(step); });
    if (!quick.show("file:///sample.pdf", "parent", false, 3, 23)
        || !waitFor([&] { return calls == 1; }) || position != 3 || length != 23) {
      return 2;
    }
    for (int code : {4, 2, 0, 1, 6, -1, 5, 3}) {
      service.emitSelectionEvent(code);
    }
    if (!waitFor([&] { return steps.size() >= 4; }) || steps != std::vector<int>{-1, -1, 1, 1}) {
      return 3;
    }
    if (!quick.show("file:///sample.pdf", "parent", false)
        || !waitFor([&] { return calls == 2; }) || position != 0 || length != 0) {
      return 4;
    }
    service.emitClosed();
    if (!waitFor([&] { return closed; })) {
      return 6;
    }
  }
  const sdbus::ServiceName name{"org.gnome.NautilusPreviewer"};
  auto sushi = sdbus::createObject(server.connection(), sdbus::ObjectPath{"/org/gnome/NautilusPreviewer"});
  sushi->addVTable(sdbus::registerMethod("ShowFile").implementedAs(
      [&](const std::string&, const std::string&, bool) { ++calls; }
  )).forInterface(sdbus::InterfaceName{"org.gnome.NautilusPreviewer2"});
  server.connection().requestName(name);
  QuickLookClient legacy(client);
  if (!legacy.show("file:///sample.pdf", "parent", false, 2, 13) || !waitFor([&] { return calls == 3; })) {
    return 5;
  }
}
