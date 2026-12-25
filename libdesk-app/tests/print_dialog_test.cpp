// An actual PrintDialog client shares a private bus with a minimal portal frontend, which reads the document it gets.
#include "app/print_dialog.h"
#include "core/deferred_call.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <iostream>
#include <map>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <unistd.h>

namespace {
  using namespace std::chrono_literals;
  using Options = std::map<std::string, sdbus::Variant>;

  bool check(bool ok, const char* label) {
    (ok ? std::cout : std::cerr) << (ok ? "PASS " : "FAIL ") << label << '\n';
    return ok;
  }
} // namespace

int main() {
  bool ok = true;
  SessionBus app;
  desk::PrintDialog dialog(&app);
  int failures = 0;
  const auto failed = [&failures] { ++failures; };

  std::FILE* file = std::tmpfile();
  std::fputs("%PDF-1.7 pages", file);
  std::fflush(file);
  const int fd = fileno(file);

  std::unique_ptr<SessionBus> service;
  const auto until = [&](const auto& ready) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!ready() && std::chrono::steady_clock::now() < deadline) {
      if (service) {
        service->processPendingEvents();
      }
      app.processPendingEvents();
      for (auto& fn : DeferredCall::takePending()) {
        fn();
      }
      std::this_thread::sleep_for(1ms);
    }
    return ready();
  };

  dialog.print("", "Nobody serves it", fd, failed);
  ok &= check(until([&] { return failures == 1; }), "without a portal the app hears that no dialog came");

  service = std::make_unique<SessionBus>(sdbus::ServiceName{busname::kPortalFrontend});
  std::string parent;
  std::string title;
  std::string body;
  bool modal = false;
  bool refuses = false;
  int calls = 0;
  auto portal = sdbus::createObject(service->connection(), sdbus::ObjectPath{"/org/freedesktop/portal/desktop"});
  portal->addVTable(sdbus::registerMethod("Print").implementedAs(
      [&](const std::string& window, const std::string& name, const sdbus::UnixFd& document, const Options& options) {
        ++calls;
        if (refuses) {
          throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.portal.Error.NotAllowed"}, "no");
        }
        parent = window;
        title = name;
        modal = options.at("modal").get<bool>();
        std::array<char, 64> bytes{};
        const ssize_t size = pread(document.get(), bytes.data(), bytes.size(), 0);
        body.assign(bytes.data(), size > 0 ? static_cast<std::size_t>(size) : 0);
        return sdbus::ObjectPath{"/org/freedesktop/portal/desktop/request/1_2/" + options.at("handle_token").get<std::string>()};
      })).forInterface("org.freedesktop.portal.Print");

  dialog.print("wayland:window", "Trail guide.pdf", fd, failed);
  ok &= check(until([&] { return calls == 1; }), "the portal is asked to print");
  ok &= check(parent == "wayland:window" && title == "Trail guide.pdf" && modal, "over the app's window, under its title");
  ok &= check(body == "%PDF-1.7 pages", "the portal can read the document from its start");
  ok &= check(fcntl(fd, F_GETFD) >= 0, "the caller keeps its own fd");

  refuses = true;
  dialog.print("", "Refused", fd, failed);
  ok &= check(until([&] { return failures == 2; }) && calls == 2, "a refusal reaches the app once");
  std::fclose(file);
  return ok ? 0 : 1;
}
