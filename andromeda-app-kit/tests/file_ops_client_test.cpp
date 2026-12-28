// Runs under dbus-run-session (meson.build): a private session bus with a fake org.andromeda.FileOps1.
#include "dbus/session_bus.h"
#include "files/file_ops_client.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <print>
#include <thread>
#include <utility>

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "file_ops_client_test: {}", what);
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

  constexpr auto kInterface = "org.andromeda.FileOps1";
  const sdbus::ObjectPath kJob{"/org/andromeda/FileOps1/job/1"};

  // The daemon side: Checksum starts a job that stays "running" until the test drops it.
  struct FakeDaemon {
    std::unique_ptr<sdbus::IConnection> connection = sdbus::createSessionBusConnection(sdbus::ServiceName{kInterface});
    std::unique_ptr<sdbus::IObject> manager = sdbus::createObject(*connection, sdbus::ObjectPath{"/org/andromeda/FileOps1"});
    std::unique_ptr<sdbus::IObject> job = sdbus::createObject(*connection, kJob);
    int refusals = 2; // the first NewFolder calls fail as if the daemon were not running
    std::mutex lock;
    std::vector<sdbus::ObjectPath> jobs;

    FakeDaemon() {
      manager
          ->addVTable(
              sdbus::registerMethod("NewFolder").implementedAs([this](const std::vector<std::uint8_t>& dir, const std::string& name) {
                if (refusals > 0) {
                  --refusals;
                  throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.DBus.Error.ServiceUnknown"}, "FileOps unavailable");
                }
                return std::string(dir.begin(), dir.end()) == "/fixture" && name == "New Folder" ? kJob : sdbus::ObjectPath{"/"};
              }),
              sdbus::registerMethod("Checksum").implementedAs([this](const std::vector<std::uint8_t>&, const std::string&) {
                {
                  const std::scoped_lock guard(lock);
                  jobs = {kJob};
                }
                manager->emitPropertiesChangedSignal(kInterface, {sdbus::PropertyName{"Jobs"}});
                return kJob;
              }),
              sdbus::registerProperty("Jobs").withGetter([this] {
                const std::scoped_lock guard(lock);
                return jobs;
              })
          )
          .forInterface(kInterface);
      job->addVTable(sdbus::registerProperty("State").withGetter([] { return std::string("running"); }))
          .forInterface("org.andromeda.FileOps1.Job");
      connection->enterEventLoopAsync();
    }

    // A daemon restart: the job leaves the list without ever settling.
    void dropJob() {
      {
        const std::scoped_lock guard(lock);
        jobs.clear();
      }
      manager->emitPropertiesChangedSignal(kInterface, {sdbus::PropertyName{"Jobs"}});
    }
  };
} // namespace

int main() {
  FakeDaemon daemon;
  SessionBus bus;
  FileOpsClient client(bus);

  std::atomic<int> failures = 0;
  std::function<void()> retry;
  std::string reason;
  // A call outside reportStartFailures answers only through its own callback: its caller shows the error itself.
  std::atomic<bool> refused = false;
  client.newFolder("/fixture", "New Folder", [&](const std::string& path, const std::string& error) {
    // The bus wrote this message, not the daemon: the user must not see it.
    refused = path.empty() && !error.empty() && !error.contains("FileOps unavailable");
  });
  bus.connection().enterEventLoopAsync();
  expect(waitFor([&] { return refused.load(); }), "an unreported call did not hear its refusal");
  expect(failures.load() == 0, "an unreported call went to the start-failure report");
  bus.connection().leaveEventLoop();

  std::atomic<bool> created = false;
  client.reportStartFailures(
      [&](const std::string& why, std::function<void()> again) {
        reason = why;
        retry = std::move(again);
        ++failures;
      },
      [&] {
        client.newFolder("/fixture", "New Folder", [&](const std::string& path, const std::string&) { created = path == kJob; });
      });
  bus.connection().enterEventLoopAsync();
  expect(waitFor([&] { return failures.load() == 1; }), "a missing daemon silently dropped NewFolder");
  expect(!reason.empty() && !reason.contains("FileOps unavailable") && retry && !created,
         "missing plain reason or retry on refused start");
  if (retry) {
    std::exchange(retry, {})();
  }
  expect(waitFor([&] { return created.load(); }), "retry did not start the original request");
  expect(failures.load() == 1, "a successful retry reported a second failure");
  bus.connection().leaveEventLoop();

  std::atomic<bool> started = false;
  std::atomic<bool> finished = false;
  std::mutex lock;
  std::string finishedError;
  client.checksum(
      "/tmp/file", "sha256", [&](const std::string& path, const std::string&) { started = !path.empty(); },
      [&](const std::string& hex, const std::string& error) {
        const std::scoped_lock guard(lock);
        finishedError = hex.empty() ? error : std::string();
        finished = true;
      }
  );
  bus.connection().enterEventLoopAsync();

  expect(waitFor([&] { return started.load(); }), "Checksum did not start a job");
  expect(waitFor([&] { return client.job(kJob) != nullptr; }), "the started job is not tracked");
  expect(!finished, "the waiter ran while the job still runs");

  std::atomic<bool> removed = false;
  client.setJobRemovedCallback([&](const std::string& path) { removed = path == kJob; });
  daemon.dropJob();
  expect(waitFor([&] { return finished.load(); }), "a job that left the daemon before it settled never finished its waiter");
  expect(waitFor([&] { return removed.load(); }), "a job that left the daemon was not reported as removed");
  {
    const std::scoped_lock guard(lock);
    expect(!finishedError.empty(), "the dropped job finished without an error");
  }

  // The service ends when idle, without a last word about its jobs: Undo must forget them.
  removed = false;
  client.checksum("/tmp/file", "sha256", {}, {});
  expect(waitFor([&] { return client.job(kJob) != nullptr; }), "the second job is not tracked");
  daemon.connection->releaseName(sdbus::ServiceName{kInterface});
  expect(waitFor([&] { return removed.load(); }), "a job of a service that ended was not reported as removed");

  bus.connection().leaveEventLoop();
  daemon.connection->leaveEventLoop();
  if (g_failures == 0) {
    std::println("file_ops_client_test: ok");
  }
  return g_failures == 0 ? 0 : 1;
}
