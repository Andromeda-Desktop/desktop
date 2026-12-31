// freedesktop_thumbnails::generate against a stand-in Thumbnailer1 on a private bus: a job not finished in time is
// dequeued, and the time to answer Queue counts against the deadline. Run under dbus-run-session.
#include "core/freedesktop_thumbnails.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "thumbnailer_deadline: %s\n", what);
      std::exit(1);
    }
  }

  constexpr std::uint32_t kHandle = 7;
} // namespace

int main() {
  const fs::path file = fs::temp_directory_path() / std::format("thumbnailer-deadline-{}.pdf", getpid());
  std::ofstream(file) << "%PDF";

  std::mutex mutex;
  std::condition_variable changed;
  bool answerQueue = true;
  std::optional<std::uint32_t> dequeued;
  std::vector<sdbus::Result<std::uint32_t>> unanswered;

  auto bus = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.freedesktop.thumbnails.Thumbnailer1"});
  auto object = sdbus::createObject(*bus, sdbus::ObjectPath{"/org/freedesktop/thumbnails/Thumbnailer1"});
  object
      ->addVTable(
          sdbus::registerMethod("Queue").implementedAs(
              [&](sdbus::Result<std::uint32_t>&& result, const std::vector<std::string>&, const std::vector<std::string>&,
                  const std::string&, const std::string&, std::uint32_t) {
                const std::lock_guard lock(mutex);
                if (answerQueue) {
                  result.returnResults(kHandle);
                } else {
                  unanswered.push_back(std::move(result));
                }
              }
          ),
          sdbus::registerMethod("Dequeue").implementedAs([&](std::uint32_t handle) {
            const std::lock_guard lock(mutex);
            dequeued = handle;
            changed.notify_all();
          })
      )
      .forInterface("org.freedesktop.thumbnails.Thumbnailer1");
  bus->enterEventLoopAsync();

  using freedesktop_thumbnails::Answer;
  check(freedesktop_thumbnails::generate(file, 192, 200ms) == Answer::Failed, "a job that never finishes is no answer");
  {
    std::unique_lock lock(mutex);
    check(changed.wait_for(lock, 5s, [&] { return dequeued.has_value(); }), "the job was left in the queue");
    check(*dequeued == kHandle, "another job was dequeued");
    answerQueue = false;
  }

  const auto started = std::chrono::steady_clock::now();
  check(freedesktop_thumbnails::generate(file, 192, 200ms) == Answer::Failed, "a silent Queue is no answer in time");
  check(std::chrono::steady_clock::now() - started < 5s, "Queue waited past the deadline");

  bus->leaveEventLoop();
  unanswered.clear(); // the calls go before their connection
  fs::remove(file);
  return 0;
}
