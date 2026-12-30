#include "async_file_wait.h"
#include "calendar/calendar_service.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n_service.h"
#include "net/http_client.h"
#include "security/secret_store.h"
#include "security/storage_key_provider.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <poll.h>
#include <span>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>

// The key of the encrypted cache can come after the first sync, when the keyring is unlocked late. The cache then fills
// in only the accounts that sync did not reach.

namespace {

  using namespace std::chrono;
  using CacheState = CalendarService::CachePersistenceState;

  class NoKeyring final : public security::SecretStoreBackend {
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

  struct Session {
    explicit Session(std::filesystem::path key) : keyFile(std::move(key)) {
      http.setOfflineMode(true);
      keys.setChangeCallback([this] { service.syncCachePersistence(); });
    }

    void giveKey() { keys.configure(StorageKeySource::File, keyFile.string(), true); }

    void pumpUntil(const std::function<bool()>& finished, bool sync = true) {
      const auto deadline = steady_clock::now() + 10s;
      while (!finished()) {
        TEST_CHECK(steady_clock::now() < deadline);
        if (sync) {
          service.tick();
        }
        for (auto& call : DeferredCall::takePending()) {
          call();
        }
        pollfd wake{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
        if (!finished() && poll(&wake, 1, 10) > 0) {
          DeferredCall::drainWakeFd();
        }
      }
    }

    void waitForCache() {
      pumpUntil([this] { return service.cachePersistenceState() == CacheState::Ready; }, false);
    }

    [[nodiscard]] std::vector<std::string> titles() const {
      std::vector<std::string> out;
      for (const CalendarEvent& event : service.snapshot().events) {
        out.push_back(event.title);
      }
      return out;
    }

    std::filesystem::path keyFile;
    ConfigService config;
    HttpClient http;
    security::SecretStore store{std::make_unique<NoKeyring>()};
    security::StorageKeyProvider keys{store};
    DirectoryWatcher dirs;
    CalendarService service{config, http, store, keys, dirs};
  };

  void writeConfig(const std::filesystem::path& root, bool enabled) {
    std::ofstream file(root / "config" / "andromeda" / "shell" / "config.toml");
    file << "[calendar]\nenabled = " << (enabled ? "true" : "false") << "\n";
    for (const char* account : {"home", "work"}) {
      file << "[calendar.account." << account << "]\ntype = \"vdir\"\npath = \"" << (root / account).string() << "\"\n";
    }
  }

  void writeEvent(const std::filesystem::path& folder, std::string_view title, days fromNow) {
    std::filesystem::create_directories(folder / "cal");
    const auto start = floor<seconds>(system_clock::now()) + fromNow;
    std::ofstream(folder / "cal" / "event.ics") << std::format(
        "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:{0}\r\nSUMMARY:{0}\r\nDTSTART:{1:%Y%m%dT%H%M%SZ}\r\n"
        "DTEND:{2:%Y%m%dT%H%M%SZ}\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
        title, start, start + 1h
    );
  }

} // namespace

TEST_MAIN(calendar_late_cache) {
  const auto root = std::filesystem::temp_directory_path() / ("calendar-late-cache-" + std::to_string(::getpid()));
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
  i18n::Service::instance().init("en");
  TEST_CHECK(security::initializeSecurityPrimitives());
  const auto keyFile = root / "storage.key";
  std::ofstream(keyFile) << std::string(64, 'a');
  writeConfig(root, true);
  writeEvent(root / "home", "Dinner", days{1});
  writeEvent(root / "work", "Removed meeting", days{2});

  {
    Session session(keyFile);
    session.giveKey();
    session.service.initialize();
    session.waitForCache();
    session.pumpUntil([&] { return session.titles().size() == 2 && session.service.hasEncryptedCache(); });
  }

  // The work calendar changed and the home one cannot be read, before the key came.
  writeEvent(root / "work", "New meeting", days{2});
  std::filesystem::remove_all(root / "home");
  {
    Session session(keyFile);
    session.service.initialize();
    const auto accounts = calendarSettings(session.config.config()).accounts;
    TEST_CHECK(accounts.size() == 2);
    session.pumpUntil([&] { return session.service.snapshot().valid; });
    TEST_CHECK(session.titles() == std::vector<std::string>{"New meeting"});
    int changes = 0;
    (void)session.service.addChangeCallback([&] { ++changes; });
    session.giveKey();
    session.waitForCache();
    TEST_CHECK((session.titles() == std::vector<std::string>{"Dinner", "New meeting"}));
    TEST_CHECK(changes > 0);
  }

  // With the calendar off, the cache shows nothing.
  writeConfig(root, false);
  {
    Session session(keyFile);
    session.service.initialize();
    session.giveKey();
    session.waitForCache();
    TEST_CHECK(session.titles().empty());
    TEST_CHECK(!session.service.snapshot().valid);
  }

  removeTree(root);
  return 0;
}
