#include "open_folders.h"

#include "core/deferred_call.h"
#include "dbus/session_bus.h"

#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <print>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using Paths = std::vector<fs::path>;

namespace {
  int failures = 0;

  void check(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "FAIL: {}", what);
      ++failures;
    }
  }

  void order() {
    open_folders::Recency use;
    check(use.order({"/b", "/a", "/b"}) == Paths{"/b", "/a"}, "a folder open twice is listed once");
    use.used("/a");
    use.used("/c");
    use.used("/b");
    use.used("/c");
    check(use.order({"/a", "/d", "/b", "/c", "/e"}) == Paths{"/c", "/b", "/a", "/d", "/e"}, "the folder used last is first");
    check(use.order({"/a"}) == Paths{"/a"}, "a folder that is closed is left out");
    for (int i = 0; i < 500; ++i) {
      use.used("/many/" + std::to_string(i));
    }
    check(use.order({"/a", "/many/499"}).front() == "/many/499", "many folders");
  }

  void names() {
    check(open_folders::captions({"src", "Work", "src"}, {"/x/one/src", "/x/Work", "/x/two/src"})
              == std::vector<std::string>{"one", "", "two"},
          "folders with one name say where they are");
    check(open_folders::captions({"src", "src"}, {"/src", "/a/src"}) == std::vector<std::string>{"/", "a"}, "at the root");
  }

  // Both sides on a private bus, each with its connection, as Files and its picker have.
  void overTheBus(const fs::path& dir) {
    constexpr const char* kName = "dev.andromeda.Files.Test";
    const Paths there{dir / "one", dir / "तस्बिर 100%", dir / "three"};
    for (const fs::path& folder : there) {
      fs::create_directories(folder);
    }
    SessionBus ours;
    int changes = 0;
    open_folders::Client client(ours, kName, [&] { ++changes; });
    std::unique_ptr<SessionBus> files;
    std::unique_ptr<open_folders::Service> service;
    Paths open;
    const auto until = [&](const std::function<bool()>& done, int turns = 500) {
      for (int i = 0; i < turns && !done(); ++i) {
        ::usleep(10'000);
        if (files) {
          files->processPendingEvents();
        }
        ours.processPendingEvents();
        for (auto& call : DeferredCall::takePending()) {
          call();
        }
      }
      return done();
    };
    check(!until([&] { return changes > 0; }, 30) && client.folders().empty(), "nothing while Files does not run");

    open = {there[0], there[1], dir / "gone"};
    files = std::make_unique<SessionBus>(sdbus::ServiceName{kName});
    service = std::make_unique<open_folders::Service>(
        *files, [&] { return open; }, [](const std::function<void()>& request) { request(); }
    );
    check(until([&] { return client.folders() == Paths{there[0], there[1]}; }), "the folders of Files, without one that is gone");

    open = {there[2]};
    service->check();
    check(until([&] { return client.folders() == open; }), "a change in Files is followed");
    const int before = changes;
    service->check();
    check(!until([&] { return changes != before; }, 30), "no news without a change");

    open.assign(20, there[0]);
    for (int i = 0; i < 20; ++i) {
      open[static_cast<std::size_t>(i)] = dir / std::to_string(i);
      fs::create_directories(open[static_cast<std::size_t>(i)]);
    }
    service->check();
    check(until([&] { return client.folders().size() == open_folders::kMost; }), "no more than five");

    service.reset();
    files.reset();
    check(until([&] { return client.folders().empty(); }), "none after Files is gone");
  }
} // namespace

int main() {
  order();
  names();
  char path[] = "/tmp/open-folders-XXXXXX";
  const fs::path dir = ::mkdtemp(path);
  overTheBus(dir);
  fs::remove_all(dir);
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
