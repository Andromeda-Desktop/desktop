// LinkShare against a stand-in org.andromeda.Link1 on a private bus: a Link that quits or restarts ends its transfers
// as failed, once each; files are opened off the calling thread for a send. Run under dbus-run-session.
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "dbus/session_bus.h"
#include "share/link_share.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <latch>
#include <map>
#include <memory>
#include <optional>
#include <poll.h>
#include <string>
#include <system_error>
#include <thread>
#include <unistd.h>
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
      using Source = sdbus::Struct<sdbus::UnixFd, std::string>;
      m_object
          ->addVTable(sdbus::registerMethod("SendFiles")
                          .implementedAs([this](const std::string&, const std::vector<Source>& files) {
                            for (const Source& file : files) {
                              char text[64]{};
                              (void)::read(file.get<0>().get(), text, sizeof(text) - 1);
                              m_sent.push_back(file.get<1>() + " " + text);
                            }
                            return std::string("sent");
                          }))
          .forInterface(kInterface);
      m_connection->enterEventLoopAsync();
    }
    ~FakeLink() { m_connection->leaveEventLoop(); }

    void finish(const std::string& id, const std::string& status) {
      m_object->emitSignal("TransferFinished")
          .onInterface(kInterface)
          .withArguments(id, status, std::vector<std::string>{});
    }

    // What arrived through SendFiles, read after a reply to it or to a later call.
    [[nodiscard]] const std::vector<std::string>& sent() const { return m_sent; }

  private:
    std::vector<std::string> m_sent;
    std::unique_ptr<sdbus::IConnection> m_connection;
    std::unique_ptr<sdbus::IObject> m_object;
  };

  template <typename F> bool pumpUntil(SessionBus& bus, F met) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!met() && std::chrono::steady_clock::now() < deadline) {
      bus.processPendingEvents();
      for (const auto& call : DeferredCall::takePending()) {
        call();
      }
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

  // Whether this process holds `dir` or anything in it open. Another thread may close a descriptor during the look.
  bool holdsOpen(const std::filesystem::path& dir) {
    const std::string root = std::filesystem::canonical(dir).string();
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
      std::error_code closed;
      if (std::filesystem::read_symlink(entry.path(), closed).string().starts_with(root)) {
        return true;
      }
    }
    return false;
  }

  // Holds every thread a hung mount may take until it is released.
  void holdMount(const std::filesystem::path& path, std::latch& released, std::latch& started) {
    for (std::size_t i = 0; i < BlockingPool::kMaxThreadsPerMount; ++i) {
      BlockingPool::instance().run(path, [&released, &started] {
        started.count_down();
        released.wait();
      });
    }
  }

  void sends(SessionBus& bus, FakeLink& daemon, LinkShare& link) {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("link-share-" + std::to_string(::getpid()));
    const std::filesystem::path remote = dir / "remote";
    std::filesystem::create_directories(remote);
    std::ofstream(dir / "one.txt") << "one";
    std::ofstream(remote / "far.txt") << "far";

    std::optional<std::string> answer;
    const auto take = [&answer](const std::string& id, const std::string& error) { answer = id + "|" + error; };
    const auto send = [&](LinkShare& from, const std::filesystem::path& file) {
      answer.reset();
      from.send("phone", {file}, take);
    };

    send(link, dir / "one.txt");
    check(pumpUntil(bus, [&] { return answer.has_value(); }), "a send was not answered");
    check(*answer == "sent|" && daemon.sent() == std::vector<std::string>{"one.txt one"}, "the file did not arrive");

    send(link, dir / "gone.txt");
    check(!answer.has_value(), "a missing file was looked for on the calling thread");
    check(pumpUntil(bus, [&] { return answer.has_value(); }), "a missing file was not answered");
    check(*answer == "|gone.txt: cannot be read", "a missing file was not named");
    answer.reset();
    link.send("phone", {dir / "one.txt", dir}, take);
    check(pumpUntil(bus, [&] { return answer.has_value(); }), "a folder was not answered");
    check(answer->ends_with(": not a regular file") && daemon.sent().size() == 1, "a folder was sent");
    check(pumpUntil(bus, [&] { return !holdsOpen(dir); }), "a descriptor of a send stays open");

    BlockingPool::instance().setMountLookup([](std::string_view path) {
      return path.find("/remote/") != std::string_view::npos ? std::string("hung") : std::string();
    });
    std::latch released{1};
    std::latch started{static_cast<std::ptrdiff_t>(BlockingPool::kMaxThreadsPerMount)};
    holdMount(remote / "far.txt", released, started);
    started.wait();
    auto window = std::make_unique<LinkShare>(bus);
    check(pumpUntil(bus, [&] { return window->devices().size() == 1; }), "no device list for the sending window");
    send(*window, remote / "far.txt");
    window.reset();
    check(!answer.has_value(), "a send on a hung mount was answered");

    // The last of these starts only once the send's job is done.
    std::latch again{1};
    std::latch after{static_cast<std::ptrdiff_t>(BlockingPool::kMaxThreadsPerMount)};
    holdMount(remote / "far.txt", again, after);
    released.count_down();
    after.wait();
    send(link, dir / "one.txt");
    check(pumpUntil(bus, [&] { return answer.has_value(); }), "a send after the hung one was not answered");
    check(daemon.sent() == std::vector<std::string>{"one.txt one", "one.txt one"}, "a closed window still sent");
    check(pumpUntil(bus, [&] { return !holdsOpen(dir); }), "a dropped send keeps its descriptor");
    again.count_down();
    std::filesystem::remove_all(dir);
  }
} // namespace

int main() {
  auto daemon = std::make_unique<FakeLink>("Old phone");
  SessionBus bus;
  LinkShare link(bus);
  check(pumpUntil(bus, [&] { return shows(link, "Old phone"); }), "no device list");
  sends(bus, *daemon, link);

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
