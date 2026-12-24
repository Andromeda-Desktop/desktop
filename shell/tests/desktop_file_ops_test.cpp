// Runs under dbus-run-session (meson.build) with a fake org.andromeda.FileOps1: the shell shows the jobs of every app,
// and touches only its own.
#include "core/timer_manager.h"
#include "dbus/session_bus.h"
#include "shell/desktop/desktop_file_ops.h"
#include "tests/test_check.h"
#include "tests/test_deferred.h"

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <vector>

namespace {
  using namespace std::chrono_literals;
  using Bytes = std::vector<std::uint8_t>;
  constexpr auto kInterface = "org.andromeda.FileOps1";
  constexpr auto kJobInterface = "org.andromeda.FileOps1.Job";

  Bytes bytes(const std::string& text) { return {text.begin(), text.end()}; }

  struct FakeJob {
    std::unique_ptr<sdbus::IObject> object;
    std::string kind;
    std::string state = "running";
    std::uint64_t doneFiles = 0;
    std::vector<std::string> calls;
  };

  struct FakeDaemon {
    std::recursive_mutex lock;
    std::map<std::string, FakeJob> jobs;
    std::unique_ptr<sdbus::IConnection> connection = sdbus::createSessionBusConnection(sdbus::ServiceName{kInterface});
    std::unique_ptr<sdbus::IObject> manager =
        sdbus::createObject(*connection, sdbus::ObjectPath{"/org/andromeda/FileOps1"});

    FakeDaemon() {
      manager
          ->addVTable(
              sdbus::registerMethod("Copy").implementedAs([this](const std::vector<Bytes>&, const Bytes&) {
                return add("copy"); // the Jobs signal goes out before the reply
              }),
              sdbus::registerProperty("Jobs").withGetter([this] {
                const std::scoped_lock guard(lock);
                std::vector<sdbus::ObjectPath> out;
                for (const auto& [path, _] : jobs) {
                  out.emplace_back(path);
                }
                return out;
              })
          )
          .forInterface(kInterface);
    }
    ~FakeDaemon() {
      connection->leaveEventLoop();
      jobs.clear(); // their objects need the connection
    }

    sdbus::ObjectPath add(const std::string& kind) {
      const std::scoped_lock guard(lock);
      const std::string path = "/org/andromeda/FileOps1/job/" + std::to_string(jobs.size() + 1);
      FakeJob& job = jobs[path];
      job.kind = kind;
      job.object = sdbus::createObject(*connection, sdbus::ObjectPath{path});
      const auto call = [this, &job](const char* name) {
        return sdbus::registerMethod(name).implementedAs([this, &job, name] {
          const std::scoped_lock inner(lock);
          job.calls.emplace_back(name);
        });
      };
      job.object
          ->addVTable(
              call("Cancel"), call("Resume"),
              sdbus::registerMethod("ResolveConflict").implementedAs([this, &job](const std::string& how, bool) {
                const std::scoped_lock inner(lock);
                job.calls.push_back(how);
              }),
              sdbus::registerProperty("Kind").withGetter([&job] { return job.kind; }),
              sdbus::registerProperty("State").withGetter([this, &job] {
                const std::scoped_lock inner(lock);
                return job.state;
              }),
              sdbus::registerProperty("DoneFiles").withGetter([this, &job] {
                const std::scoped_lock inner(lock);
                return job.doneFiles;
              }),
              sdbus::registerProperty("TotalFiles").withGetter([] { return std::uint64_t{200}; }),
              sdbus::registerProperty("Undoable").withGetter([] { return false; }),
              sdbus::registerProperty("Current").withGetter([] { return bytes("/a/photo.jpg"); }),
              sdbus::registerProperty("Conflict").withGetter([this, &job] {
                const std::scoped_lock inner(lock);
                const bool asks = job.state == "conflict";
                return sdbus::Struct<Bytes, Bytes>{bytes(asks ? "/a/plan.txt" : ""), bytes(asks ? "/b/plan.txt" : "")};
              }),
              sdbus::registerProperty("Destination").withGetter([] { return bytes("/b"); })
          )
          .forInterface(kJobInterface);
      manager->emitPropertiesChangedSignal(kInterface, {sdbus::PropertyName{"Jobs"}});
      return sdbus::ObjectPath{path};
    }

    void set(const std::string& path, const std::string& state, std::uint64_t doneFiles) {
      const std::scoped_lock guard(lock);
      FakeJob& job = jobs.at(path);
      job.state = state;
      job.doneFiles = doneFiles;
      job.object->emitPropertiesChangedSignal(kJobInterface, {sdbus::PropertyName{"Conflict"}, sdbus::PropertyName{"State"}, sdbus::PropertyName{"DoneFiles"}});
    }

    std::vector<std::string> calls(const std::string& path) {
      const std::scoped_lock guard(lock);
      return jobs.at(path).calls;
    }
  };

  SessionBus* g_bus = nullptr;

  // Turns the loop until `done`, or for all of `limit`.
  template <typename F> bool turn(F done, std::chrono::milliseconds limit = 4s) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
      g_bus->processPendingEvents();
      TimerManager::instance().tick();
      (void)runDeferredOnce(5ms);
      if (done()) {
        return true;
      }
    }
    return false;
  }
} // namespace

int main() {
  using State = DesktopFileOps::State;
  using Kind = DesktopFileOps::Kind;
  using Calls = std::vector<std::string>;
  SessionBus bus;
  g_bus = &bus;
  DesktopFileOps ops(&bus);
  int changes = 0;
  ops.setOnProgress([&changes] { ++changes; });
  int errors = 0;
  ops.setOnError([&errors](Kind, const std::string&) { ++errors; });
  TEST_CHECK(!turn([&] { return !ops.progress().empty(); }, 200ms));

  auto daemon = std::make_unique<FakeDaemon>();
  // Another app's jobs: a copy shows, a storage scan does not.
  const std::string copy = daemon->add("copy");
  const std::string scan = daemon->add("storage_scan");
  daemon->connection->enterEventLoopAsync();
  TEST_CHECK(turn([&] { return !ops.progress().empty(); }));
  auto shown = ops.progress();
  TEST_CHECK(shown.size() == 1 && shown[0].path == copy && shown[0].kind == Kind::Copy && shown[0].items == 200U);
  TEST_CHECK(shown[0].current == "photo.jpg" && shown[0].destination == "/b" && shown[0].state == State::Runs);

  // Less than a percent more: nothing to draw again.
  daemon->set(copy, "running", 50);
  TEST_CHECK(turn([&] { return ops.progress()[0].fraction == 0.25F; }));
  const int before = changes;
  daemon->set(copy, "running", 50);
  TEST_CHECK(!turn([&] { return changes != before; }, 200ms));

  // Its name clash belongs to the app that started it.
  daemon->set(copy, "conflict", 50);
  TEST_CHECK(turn([&] { return ops.progress()[0].state == State::Asks; }));
  TEST_CHECK(ops.progress()[0].current == "plan.txt");
  daemon->set(copy, "paused", 50);
  TEST_CHECK(turn([&] { return ops.progress()[0].state == State::Paused; }));
  ops.resume(copy);
  TEST_CHECK(turn([&] { return !daemon->calls(copy).empty(); }));
  ops.cancel(copy);
  TEST_CHECK(turn([&] { return daemon->calls(copy).size() == 2; }));
  TEST_CHECK(daemon->calls(copy) == Calls({"Resume", "Cancel"}));

  // A job of the shell: listed by the daemon before the reply, shown once, and its clash keeps both.
  bool accepted = false;
  TEST_CHECK(ops.transfer(false, {"/a/x", "/a/y"}, "/b", [&accepted](bool ok) { accepted = ok; }));
  TEST_CHECK(turn([&] { return ops.progress().size() == 2; }));
  shown = ops.progress();
  const std::string own = shown[1].path;
  TEST_CHECK(shown[0].path == copy && shown[1].items == 2U);
  daemon->set(own, "conflict", 0);
  TEST_CHECK(turn([&] { return daemon->calls(own) == Calls{"keep_both"}; }));
  TEST_CHECK(ops.progress()[1].state == State::Runs);

  // The end: both leave, the daemon keeps them in its list, and they do not come back with the next job.
  daemon->set(own, "done", 2);
  daemon->set(copy, "failed", 50);
  TEST_CHECK(turn([&] { return ops.progress().empty(); }) && accepted && errors == 0);
  (void)daemon->add("move");
  TEST_CHECK(turn([&] { return !ops.progress().empty(); }));
  TEST_CHECK(ops.progress().size() == 1 && ops.progress()[0].kind == Kind::Move);

  // The daemon stops: nothing runs any more.
  daemon.reset();
  TEST_CHECK(turn([&] { return ops.progress().empty(); }));
  return 0;
}
