#include "async_file_wait.h"
#include "calendar/calendar_service.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n_service.h"
#include "net/http_client.h"
#include "security/secret_store.h"
#include "security/storage_key_provider.h"
#include "tests/async_file_wait.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <poll.h>
#include <print>
#include <string>
#include <unistd.h>

namespace {

  int g_failures = 0;

  void expect(bool condition, const std::string& message) {
    if (!condition) {
      std::println(stderr, "calendar_stale_refresh_test: FAIL: {}", message);
      ++g_failures;
    }
  }

  class UnavailableBackend final : public security::SecretStoreBackend {
  public:
    security::SecretStoreBackendResult probe(security::SecretStoreCancellation&) override { return unavailable(); }
    security::SecretStoreBackendResult
    lookup(const security::SecretStoreAttributes&, security::SecretStoreCancellation&) override {
      return unavailable();
    }
    security::SecretStoreBackendResult store(
        const security::SecretStoreAttributes&, std::span<const std::uint8_t>, const std::string&,
        security::SecretStoreCancellation&
    ) override {
      return unavailable();
    }
    security::SecretStoreBackendResult
    erase(const security::SecretStoreAttributes&, security::SecretStoreCancellation&) override {
      return unavailable();
    }

  private:
    static security::SecretStoreBackendResult unavailable() {
      return {
          .status = security::SecretStoreStatus::Unavailable,
          .errorCategory = security::SecretStoreErrorCategory::ProviderUnavailable,
      };
    }
  };

  enum class MidRefresh { Nothing, Disable, AskAgain };

  struct Outcome {
    std::size_t events = 0;
    int nextWakeMs = -1;
  };

  void writeConfig(const std::filesystem::path& path, const std::filesystem::path& vdir, bool enabled) {
    std::ofstream file(path);
    file << "[calendar]\nenabled = " << (enabled ? "true" : "false") << "\n[calendar.account.work]\ntype = \"vdir\"\n"
         << "path = \"" << vdir.string() << "\"\n";
  }

  std::string icsTimestamp(std::chrono::system_clock::time_point tp) {
    const std::time_t t = std::chrono::system_clock::to_time_t(tp);
    std::tm utc{};
    gmtime_r(&t, &utc);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%dT%H%M%SZ", &utc);
    return buf;
  }

  // What the service shows once the vdir reply arrives, and when it wakes next; `mid` happens before the reply.
  Outcome afterLateReply(const std::filesystem::path& root, MidRefresh mid) {
    const auto configPath = root / "config" / "andromeda" / "shell" / "config.toml";
    const auto vdir = root / "vdir";
    writeConfig(configPath, vdir, true);

    ConfigService config;
    HttpClient http;
    http.setOfflineMode(true);
    security::SecretStore store{std::make_unique<UnavailableBackend>()};
    security::StorageKeyProvider keys{store};
    DirectoryWatcher dirs;
    CalendarService calendar(config, http, store, keys, dirs);
    calendar.initialize();

    const CalendarConfig::Account account = calendarSettings(config.config()).accounts.at(0);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!calendar.accountStatus(account).phase.has_value()) {
      if (std::chrono::steady_clock::now() > deadline) {
        expect(false, "refresh did not start");
        return {};
      }
      calendar.tick();
      if (calendar.accountStatus(account).phase.has_value()) {
        break;
      }
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
      pollfd pfd{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
      if (poll(&pfd, 1, 10) > 0) {
        DeferredCall::drainWakeFd();
      }
    }

    if (mid == MidRefresh::Disable) {
      writeConfig(configPath, vdir, false);
      config.forceReload();
    } else if (mid == MidRefresh::AskAgain) {
      calendar.requestRefresh();
    }
    // The worker reply is still queued in DeferredCall: only this pump delivers it. Other work, such as a save of the
    // state file, may report there too, so it goes on until nothing came for a moment.
    const auto replyBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::size_t delivered = 0;
    bool quiet = false;
    while ((delivered == 0 || !quiet) && std::chrono::steady_clock::now() < replyBy) {
      auto calls = DeferredCall::takePending();
      for (auto& call : calls) {
        call();
      }
      delivered += calls.size();
      pollfd pfd{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
      quiet = calls.empty() && poll(&pfd, 1, 200) == 0;
      if (!quiet) {
        DeferredCall::drainWakeFd();
      }
    }
    expect(delivered > 0 && quiet, "the worker reply was delivered after the refresh started");
    return {.events = calendar.snapshot().events.size(), .nextWakeMs = calendar.pollTimeoutMs()};
  }

} // namespace

TEST_MAIN(calendar_stale_refresh) {
  const auto root = std::filesystem::temp_directory_path() / ("noctalia-calendar-stale-test-" + std::to_string(::getpid()));
  removeTree(root);
  std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
  std::filesystem::create_directories(root / "state");
  std::filesystem::create_directories(root / "cache");
  std::filesystem::create_directories(root / "vdir" / "cal");
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
  i18n::Service::instance().init("en");

  const auto start = std::chrono::system_clock::now() + std::chrono::hours(24);
  {
    std::ofstream ics(root / "vdir" / "cal" / "e.ics");
    ics << "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:stale-1\r\nSUMMARY:Late\r\nDTSTART:"
        << icsTimestamp(start) << "\r\nDTEND:" << icsTimestamp(start + std::chrono::hours(1))
        << "\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
  }

  const auto fresh = [&root] {
    removeTree(root / "cache");
    std::filesystem::create_directories(root / "cache");
  };
  const Outcome quiet = afterLateReply(root, MidRefresh::Nothing);
  expect(quiet.events == 1, "enabled calendar should publish the vdir event");
  expect(quiet.nextWakeMs > 0, "a finished refresh should not start again at once");
  fresh();
  const Outcome again = afterLateReply(root, MidRefresh::AskAgain);
  expect(again.events == 1, "a refresh asked for during another must not drop its events");
  expect(again.nextWakeMs == 0, "a refresh asked for during another should start when that one ends");
  fresh();
  expect(
      afterLateReply(root, MidRefresh::Disable).events == 0,
      "a reply after the calendar was disabled must not publish events"
  );

  removeTree(root);
  return g_failures == 0 ? 0 : 1;
}
