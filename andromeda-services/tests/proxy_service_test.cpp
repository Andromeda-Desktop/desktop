// The proxy service's client against a fake org.andromeda.Proxy1 on a private bus, when a failing proxy is told, and
// what children get for the relay.
#include "core/process/process.h"
#include "dbus/andromeda/proxy_notices.h"
#include "dbus/andromeda/proxy_service.h"
#include "dbus/session_bus.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace std::chrono_literals;

namespace {

  int gFailed = 0;

#define CHECK(condition)                                                                                               \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                        \
      ++gFailed;                                                                                                       \
    }                                                                                                                  \
  } while (false)

  using VariantMap = std::map<std::string, sdbus::Variant>;
  const sdbus::ServiceName kName{"org.andromeda.Proxy1"};
  const sdbus::InterfaceName kInterface{"org.andromeda.Proxy1"};

  VariantMap row(const std::string& id, const std::string& kind, const std::string& state, const std::string& reason) {
    return {
        {"id", sdbus::Variant(id)},
        {"name", sdbus::Variant(std::string("Office"))},
        {"address", sdbus::Variant(std::string("proxy:8080"))},
        {"kind", sdbus::Variant(kind)},
        {"networks", sdbus::Variant(std::vector<std::string>{"uuid-1"})},
        {"direct", sdbus::Variant(std::vector<std::string>{"*.office.example"})},
        {"user", sdbus::Variant(std::string("ann"))},
        {"on", sdbus::Variant(true)},
        {"state", sdbus::Variant(state)},
        {"reason", sdbus::Variant(reason)},
        {"asks", sdbus::Variant(std::string("http://asks:3128"))},
    };
  }

  struct FakeProxy {
    std::unique_ptr<sdbus::IConnection> connection = sdbus::createSessionBusConnection();
    std::unique_ptr<sdbus::IObject> object =
        sdbus::createObject(*connection, sdbus::ObjectPath{"/org/andromeda/Proxy1"});
    std::vector<VariantMap> proxies;
    std::string problem;
    std::string address;
    std::string foreign;
    std::string foreignGnome;
    std::vector<std::string> calls;
    VariantMap entry;
    bool refuse = false;

    void say(const std::string& call) {
      calls.push_back(call);
      if (refuse) {
        throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.DBus.Error.InvalidArgs"}, "not that host");
      }
    }

    // An older relay has no ForeignGnomeProxy.
    explicit FakeProxy(bool older = false) {
      if (!older) {
        object->addVTable(
                  sdbus::registerProperty("ForeignGnomeProxy").withGetter([this] { return foreignGnome; })
        ).forInterface(kInterface);
      }
      object
          ->addVTable(
              sdbus::registerMethod("Add").implementedAs([this](const VariantMap& added) {
                entry = added;
                say("Add");
                return std::string("new");
              }),
              sdbus::registerMethod("Change").implementedAs([this](const std::string& id, const VariantMap& changed) {
                entry = changed;
                say("Change " + id);
              }),
              sdbus::registerMethod("Remove").implementedAs([this](const std::string& id) { say("Remove " + id); }),
              sdbus::registerMethod("Switch").implementedAs([this](const std::string& id, bool on) {
                say("Switch " + id + (on ? " on" : " off"));
              }),
              sdbus::registerMethod("SetPassword")
                  .implementedAs([this](
                                     const std::string& id, const std::string& user, const std::string& password,
                                     const std::string& host
                                 ) { say("SetPassword " + id + "|" + user + "|" + password + "|" + host); }),
              sdbus::registerMethod("Check").implementedAs([this](const std::string& given) {
                say("Check " + given);
                return VariantMap{
                    {"kind", sdbus::Variant(std::string("socks5"))},
                    {"answers", sdbus::Variant(true)},
                    {"reason", sdbus::Variant(std::string("wrong-password"))},
                    {"wants-password", sdbus::Variant(true)},
                };
              }),
              sdbus::registerProperty("Proxies").withGetter([this] { return proxies; }),
              sdbus::registerProperty("ListProblem").withGetter([this] { return problem; }),
              sdbus::registerProperty("Address").withGetter([this] { return address; }),
              sdbus::registerProperty("ForeignProxy").withGetter([this] { return foreign; })
          )
          .forInterface(kInterface);
    }

    void changed(const char* property) {
      object->emitPropertiesChangedSignal(kInterface, {sdbus::PropertyName{property}});
    }
  };

  struct Loop {
    SessionBus& bus;
    FakeProxy& fake;

    bool run(const std::function<bool()>& ready, std::chrono::milliseconds limit = 5s) {
      const auto end = std::chrono::steady_clock::now() + limit;
      while (!ready() && std::chrono::steady_clock::now() < end) {
        bus.processPendingEvents();
        while (fake.connection->processPendingEvent()) {
        }
        std::this_thread::sleep_for(1ms);
      }
      return ready();
    }

    // Both sides have handled what was sent before this returns.
    void settle() {
      bool answered = false;
      auto ping = sdbus::createProxy(
          bus.connection(), sdbus::ServiceName{fake.connection->getUniqueName()},
          sdbus::ObjectPath{"/org/andromeda/Proxy1"}
      );
      ping->callMethodAsync("Ping")
          .onInterface("org.freedesktop.DBus.Peer")
          .uponReplyInvoke([&answered](std::optional<sdbus::Error>) { answered = true; });
      run([&answered] { return answered; });
      CHECK(answered);
    }
  };

  void lateRestartedAndParsed(SessionBus& bus, FakeProxy& fake) {
    Loop loop{bus, fake};
    ProxyBusService service(bus);
    int changes = 0;
    service.setChangeCallback([&changes] { ++changes; });

    // Missing: nothing to show, also after asking for it.
    service.refresh();
    bool refused = false;
    service.remove("x", [&refused](std::optional<ProxyError> error) {
      refused = error.has_value() && !error->invalid;
    });
    CHECK(loop.run([&refused] { return refused; }));
    CHECK(!service.list().has_value() && changes == 0);

    fake.proxies = {
        row("a", "https", "in-use", ""),   row("b", "setup-file", "failing", "setup-file"),
        row("c", "quic", "resting", ""),   row("d", "socks5", "failing", "something-new"),
        row("e", "direct", "waiting", ""), row("f", "http", "failing", ""),
    };
    fake.problem = "broken";
    fake.address = "http://127.0.0.1:4000";
    fake.foreign = "http://other:1";
    fake.foreignGnome = "gnome.other:3128";
    fake.connection->requestName(kName);
    CHECK(loop.run([&service] { return service.list().has_value(); }));
    if (!service.list().has_value()) {
      return;
    }
    const ProxyList list = *service.list();
    CHECK(changes == 1 && list.proxies.size() == 6);
    CHECK(list.unreadable && list.address == "http://127.0.0.1:4000" && list.foreignProxy == "http://other:1");
    CHECK(list.foreignGnomeProxy == "gnome.other:3128");
    CHECK(
        (list.proxies[0]
         == ProxyEntry{
             .id = "a",
             .name = "Office",
             .address = "proxy:8080",
             .kind = ProxyKind::Https,
             .networks = {"uuid-1"},
             .direct = {"*.office.example"},
             .user = "ann",
             .on = true,
             .state = ProxyState::InUse,
             .reason = ProxyReason::None,
             .asks = "http://asks:3128"
         })
    );
    CHECK(list.proxies[1].kind == ProxyKind::SetupFile && list.proxies[1].reason == ProxyReason::SetupFile);
    CHECK(list.proxies[2].kind == ProxyKind::Http && list.proxies[2].state == ProxyState::Off);
    CHECK(list.proxies[3].kind == ProxyKind::Socks5 && list.proxies[3].reason == ProxyReason::NoAnswer);
    CHECK(list.proxies[4].kind == ProxyKind::Direct && list.proxies[4].state == ProxyState::Waiting);
    CHECK(list.proxies[5].state == ProxyState::Failing && list.proxies[5].reason == ProxyReason::NoAnswer);

    fake.proxies = {row("a", "http", "off", "")};
    fake.problem.clear();
    fake.changed("Proxies");
    fake.changed("ListProblem");
    CHECK(loop.run([&service] { return service.list()->proxies.size() == 1 && !service.list()->unreadable; }));
    CHECK(service.list()->address == "http://127.0.0.1:4000");
    const int settled = changes;
    fake.changed("Proxies");
    loop.settle();
    CHECK(changes == settled);

    // A restart: gone while the proxies matter, back with the new owner.
    fake.connection->releaseName(kName);
    CHECK(loop.run([&service] { return !service.list().has_value(); }));
    fake.connection->requestName(kName);
    CHECK(loop.run([&service] { return service.list().has_value(); }));

    // Idle exit: it had nothing, so what it said stays.
    fake.proxies.clear();
    fake.address.clear();
    fake.changed("Proxies");
    fake.changed("Address");
    CHECK(loop.run([&service] { return service.list()->proxies.empty() && service.list()->address.empty(); }));
    const int before = changes;
    fake.connection->releaseName(kName);
    loop.settle();
    loop.run([] { return false; }, 100ms);
    CHECK(service.list().has_value() && changes == before);
  }

  void callsCarryWhatWasGiven(SessionBus& bus, FakeProxy& fake) {
    Loop loop{bus, fake};
    fake.connection->requestName(kName);
    fake.calls.clear();
    ProxyBusService service(bus);
    int done = 0;
    std::optional<ProxyError> last;
    const auto record = [&](std::optional<ProxyError> error) {
      ++done;
      last = std::move(error);
    };
    const auto wait = [&](int count) { CHECK(loop.run([&done, count] { return done == count; })); };

    service.setPassword("a", "ann", security::SecureBuffer("se cret"), "proxy:8080", record);
    wait(1);
    CHECK(fake.calls.back() == "SetPassword a|ann|se cret|proxy:8080" && !last.has_value());
    fake.refuse = true;
    service.setPassword("a", "ann", security::SecureBuffer("se cret"), "old:1", record);
    wait(2);
    CHECK(last.has_value() && last->invalid && last->message == "not that host");
    fake.refuse = false;

    ProxyFields fields;
    fields.name = "Office";
    fields.address = "proxy:8080";
    fields.user = "a@b";
    fields.password = security::SecureBuffer("p:/@ %#?");
    fields.networks = std::vector<std::string>{"uuid-1"};
    service.add(std::move(fields), record);
    wait(3);
    CHECK(!last.has_value() && !fake.entry.contains("password"));
    CHECK(fake.entry.at("address").get<std::string>() == "a%40b:p%3A%2F%40%20%25%23%3F@proxy:8080");
    CHECK(fake.entry.at("user").get<std::string>() == "a@b" && fake.entry.at("name").get<std::string>() == "Office");
    CHECK(fake.entry.at("networks").get<std::vector<std::string>>() == std::vector<std::string>{"uuid-1"});
    CHECK(!fake.entry.contains("direct"));

    ProxyFields changed;
    changed.address = "http://old:word@proxy:3128/";
    changed.user = "ann";
    changed.password = security::SecureBuffer("new");
    service.change("a", std::move(changed), record);
    wait(4);
    CHECK(fake.calls.back() == "Change a");
    CHECK(fake.entry.at("address").get<std::string>() == "http://ann:new@proxy:3128/");

    ProxyFields plain;
    plain.address = "http://old@proxy:3128";
    service.change("a", std::move(plain), record);
    wait(5);
    CHECK(fake.entry.at("address").get<std::string>() == "http://old@proxy:3128" && fake.entry.size() == 1);

    service.setSwitch("a", false, record);
    wait(6);
    service.remove("a", record);
    wait(7);
    CHECK(fake.calls[fake.calls.size() - 2] == "Switch a off" && fake.calls.back() == "Remove a");

    std::optional<std::expected<ProxyCheck, ProxyError>> checked;
    service.check("proxy:1", [&checked](std::expected<ProxyCheck, ProxyError> result) { checked = std::move(result); });
    CHECK(loop.run([&checked] { return checked.has_value(); }));
    CHECK(
        checked.has_value()
        && checked->has_value()
        && (*checked)->kind == ProxyKind::Socks5
        && (*checked)->answers
        && (*checked)->reason == ProxyReason::WrongPassword
        && (*checked)->wantsPassword
    );
    fake.refuse = true;
    checked.reset();
    service.check("nonsense", [&checked](std::expected<ProxyCheck, ProxyError> result) {
      checked = std::move(result);
    });
    CHECK(loop.run([&checked] { return checked.has_value(); }));
    CHECK(checked.has_value() && !checked->has_value() && checked->error().invalid);
    fake.refuse = false;

    // A reply that comes after the service object is gone reaches nobody.
    auto dropped = std::make_unique<ProxyBusService>(bus);
    int late = 0;
    dropped->remove("a", [&late](std::optional<ProxyError>) { ++late; });
    dropped.reset();
    loop.settle();
    CHECK(late == 0);
    fake.connection->releaseName(kName);
  }

  void anOlderRelayNamesNoGnomeProxy(SessionBus& bus) {
    FakeProxy fake(true);
    Loop loop{bus, fake};
    fake.address = "http://127.0.0.1:4000";
    fake.connection->requestName(kName);
    ProxyBusService service(bus);
    CHECK(loop.run([&service] { return service.list().has_value(); }));
    CHECK(service.list().has_value() && service.list()->address == fake.address);
    CHECK(service.list().has_value() && service.list()->foreignGnomeProxy.empty());
    fake.connection->releaseName(kName);
  }

  void toldOncePerEpisode() {
    std::vector<std::string> told;
    ProxyReason why = ProxyReason::None;
    ProxyNotices notices([&told, &why](const std::string& name, ProxyReason reason) {
      told.push_back(name);
      why = reason;
    });
    const auto proxy = [](ProxyState state, const char* id = "a") {
      return ProxyEntry{.id = id, .name = id, .state = state};
    };
    const ProxyNotices::Link home{.online = true, .id = "home"};
    const ProxyNotices::Link office{.online = true, .id = "office"};

    // Failing before the network is known: told once it is.
    notices.setProxies({proxy(ProxyState::Failing)});
    CHECK(told.empty());
    ProxyEntry locked = proxy(ProxyState::Failing);
    locked.reason = ProxyReason::WrongPassword;
    notices.setProxies({locked});
    notices.setLink(home);
    CHECK(told == std::vector<std::string>{"a"} && why == ProxyReason::WrongPassword);

    notices.setProxies({proxy(ProxyState::Failing)});
    notices.setProxies({proxy(ProxyState::Waiting)});
    notices.setProxies({proxy(ProxyState::Failing)});
    CHECK(told.size() == 1);

    // Worked once, then failed again.
    notices.setProxies({proxy(ProxyState::InUse)});
    notices.setProxies({proxy(ProxyState::Failing)});
    CHECK(told.size() == 2);

    // Another network: the old failure is not said again, a new one is.
    notices.setLink(office);
    notices.setProxies({proxy(ProxyState::Failing)});
    CHECK(told.size() == 2);
    notices.setProxies({proxy(ProxyState::Waiting)});
    notices.setLink(home);
    notices.setProxies({proxy(ProxyState::Failing)});
    CHECK(told.size() == 3);

    // No network: nothing, also not for the same failure once it is back.
    notices.setProxies({proxy(ProxyState::InUse)});
    notices.setLink({.online = false, .id = "home"});
    notices.setProxies({proxy(ProxyState::Failing)});
    notices.setLink(home);
    notices.setProxies({proxy(ProxyState::Failing)});
    CHECK(told.size() == 3);
  }

  // What a child started from here gets for the relay.
  void childrenGetTheRelay() {
    for (const char* name :
         {"http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY", "no_proxy", "NO_PROXY"}) {
      unsetenv(name);
    }
    const std::string print = R"(printf '%s|%s|%s|%s' "$http_proxy" "$HTTPS_PROXY" "$all_proxy" "$no_proxy")";
    const std::string relay = "http://127.0.0.1:4000";
    const std::string all = relay + '|' + relay + '|' + relay + "|localhost,127.0.0.1,::1";
    CHECK(process::runShellSync(print).out == "|||");
    process::setRelayProxy(relay);
    CHECK(process::runShellSync(print).out == all);
    CHECK(std::getenv("http_proxy") == nullptr);
    process::RunOptions own;
    own.env.push_back({"http_proxy", "http://caller:1"});
    CHECK(process::runShellSync(print, own).out == "http://caller:1" + all.substr(relay.size()));

    // A detached child, as an app started without the user manager.
    const auto file = std::filesystem::temp_directory_path() / std::format("proxy-env-{}", getpid());
    const std::string done = file.string() + ".done";
    CHECK(process::runAsync({"/bin/sh", "-c", print + " > \"$0\" && mv \"$0\" \"$0.done\"", file.string()}));
    for (int i = 0; i < 5000 && !std::filesystem::exists(done); ++i) {
      std::this_thread::sleep_for(1ms);
    }
    std::stringstream written;
    written << std::ifstream(done).rdbuf();
    CHECK(written.str() == all);
    std::filesystem::remove(done);

    // The user's own list of direct hosts stays.
    setenv("no_proxy", "intranet", 1);
    CHECK(process::runShellSync(print).out == relay + '|' + relay + '|' + relay + "|intranet");
    // Another program's proxy is left alone.
    setenv("HTTPS_PROXY", "http://other:1", 1);
    CHECK(process::runShellSync(print).out == "|http://other:1||intranet");
    unsetenv("HTTPS_PROXY");
    unsetenv("no_proxy");
    process::setRelayProxy("");
    CHECK(process::runShellSync(print).out == "|||");
  }

} // namespace

int main() {
  childrenGetTheRelay();
  SessionBus bus;
  {
    FakeProxy fake;
    lateRestartedAndParsed(bus, fake);
  }
  {
    FakeProxy fake;
    callsCarryWhatWasGiven(bus, fake);
  }
  anOlderRelayNamesNoGnomeProxy(bus);
  toldOncePerEpisode();
  return gFailed == 0 ? 0 : 1;
}
