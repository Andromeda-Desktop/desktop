// LinkShare against a stand-in org.andromeda.Link1 on a private bus: a Link that quits or restarts ends its transfers
// as failed, once each. Run under dbus-run-session.
#include "dbus/session_bus.h"
#include "share/link_share.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <poll.h>
#include <string>
#include <vector>

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "link_share: %s\n", what);
      std::exit(1);
    }
  }

  constexpr auto kInterface = "org.andromeda.Link1";

  class FakeLink {
  public:
    explicit FakeLink(const std::string& phone)
        : m_connection(sdbus::createSessionBusConnection(sdbus::ServiceName{kInterface})),
          m_object(sdbus::createObject(*m_connection, sdbus::ObjectPath{"/org/andromeda/Link1"})) {
      using Device = sdbus::Struct<std::string, std::string, bool>;
      m_object
          ->addVTable(
              sdbus::registerProperty("Devices").withGetter([phone] {
                return std::vector<Device>{Device{"phone", phone, true}};
              }),
              sdbus::registerProperty("DeviceInfo").withGetter([] {
                return std::map<std::string, std::map<std::string, sdbus::Variant>>{};
              })
          )
          .forInterface(kInterface);
      m_connection->enterEventLoopAsync();
    }
    ~FakeLink() { m_connection->leaveEventLoop(); }

    void finish(const std::string& id, const std::string& status) {
      m_object->emitSignal("TransferFinished")
          .onInterface(kInterface)
          .withArguments(id, status, std::vector<std::string>{});
    }

  private:
    std::unique_ptr<sdbus::IConnection> m_connection;
    std::unique_ptr<sdbus::IObject> m_object;
  };

  template <typename F> bool pumpUntil(SessionBus& bus, F met) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!met() && std::chrono::steady_clock::now() < deadline) {
      bus.processPendingEvents();
      if (!met() && !bus.hasPendingEvents()) {
        const auto data = bus.getPollData();
        pollfd fd{data.fd, data.events, 0};
        (void)poll(&fd, 1, 20);
      }
    }
    return met();
  }

  bool shows(const LinkShare& link, const std::string& phone) {
    return link.devices().size() == 1 && link.devices().front().name == phone;
  }
} // namespace

int main() {
  auto daemon = std::make_unique<FakeLink>("Old phone");
  SessionBus bus;
  LinkShare link(bus);
  check(pumpUntil(bus, [&] { return shows(link, "Old phone"); }), "no device list");

  std::vector<std::string> ends;
  const auto record = [&ends](const std::string& id) {
    return [&ends, id](const std::string& status, const std::string&) { ends.push_back(id + " " + status); };
  };
  link.watch("one", {.progress = {}, .finished = [&](const std::string& status, const std::string& message) {
                       record("one")(status, message);
                       link.watch("again", {.progress = {}, .finished = record("again")});
                     }});
  link.watch("two", {.progress = {}, .finished = record("two")});
  daemon.reset();
  check(pumpUntil(bus, [&] { return ends.size() == 2; }), "a transfer outlived its Link");
  check(ends == std::vector<std::string>{"one failed", "two failed"}, "the lost transfers did not fail once each");

  daemon = std::make_unique<FakeLink>("New phone");
  check(pumpUntil(bus, [&] { return shows(link, "New phone"); }), "the new Link was not asked for its devices");
  daemon->finish("one", "done");
  daemon->finish("again", "done");
  check(pumpUntil(bus, [&] { return ends.size() >= 3; }), "a transfer started from a callback was lost");
  check(ends.size() == 3 && ends.back() == "again done", "an ended transfer ended again");

  // The first callback closes the window that owns the LinkShare: the other transfers still end.
  auto window = std::make_unique<LinkShare>(bus);
  check(pumpUntil(bus, [&] { return shows(*window, "New phone"); }), "no device list for the second window");
  window->watch("closes", {.progress = {}, .finished = [&](const std::string& status, const std::string& message) {
                             record("closes")(status, message);
                             window.reset();
                           }});
  window->watch("other", {.progress = {}, .finished = record("other")});
  daemon.reset();
  check(pumpUntil(bus, [&] { return ends.size() == 5; }), "closing the window dropped a transfer");
  check(!window && ends[3] == "closes failed" && ends[4] == "other failed", "the transfers did not end in failure");
  return 0;
}
