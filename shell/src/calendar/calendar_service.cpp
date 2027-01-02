#include "calendar/calendar_service.h"

#include "calendar/android_calendars.h"
#include "calendar/caldav_client.h"
#include "calendar/caldav_discovery.h"
#include "calendar/calendar_cache.h"
#include "calendar/calendar_discovery_state.h"
#include "calendar/calendar_reminders.h"
#include "calendar/event_merge.h"
#include "calendar/ical_parser.h"
#include "calendar/sync_failure.h"
#include "calendar/vdir_reader.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/idle_worker_slots.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/shared_worker.h"
#include "core/sys/secure_wipe.h"
#include "i18n/i18n.h"
#include "net/http_client.h"
#include "net/url_open.h"
#include "notification/notification_manager.h"
#include "protocols/xdg_dirs.h"
#include "security/secret_store.h"
#include "time/time_format.h"
#include "util/event_link.h"
#include "util/json_text.h"

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <stop_token>
#include <thread>
#include <unistd.h>
#include <unordered_set>
#include <utility>

namespace {
  constexpr Logger kLog("calendar");
  constexpr const char* kCredentialOwner = "calendar_credentials";
  constexpr const char* kSecurityMigrationOwner = "security_migrations";
  constexpr const char* kCalendarCredentialMigration = "calendar_credentials_v1";
  constexpr const char* kCalendarDiscoveryOwner = "calendar_discovery";
  constexpr const char* kCalendarSyncOwner = "calendar_sync";
  constexpr const char* kICloudCalDavServerUrl = "https://caldav.icloud.com/";
  constexpr auto kConnectPollInterval = std::chrono::seconds{2};
  // Wide enough for month navigation in the control-center calendar (~1 year each way).
  constexpr auto kWindowBefore = std::chrono::hours{24 * 365};
  constexpr auto kWindowAfter = std::chrono::hours{24 * 365};
  constexpr std::size_t kMaxCacheBytes = 32U * 1024U * 1024U;
  // Ceiling on the events one vdir account may contribute. A vdir tree is arbitrary user data with no
  // server-side bound, so the read stops here rather than growing the snapshot without limit.
  constexpr std::size_t kMaxVdirEventsPerAccount = 100'000;
  // The account, and the color of its first calendar, that the first event added on this computer makes.
  constexpr const char* kLocalAccountId = "this_computer";
  constexpr const char* kLocalCalendarColor = "#d13f86";
  constexpr std::size_t kMaxUndo = 50;
  constexpr auto kAndroidTimeout = std::chrono::seconds{20};
  constexpr std::size_t kMaxAndroidBytes = 64U * 1024U * 1024U;

  std::int64_t toUnix(std::chrono::system_clock::time_point tp) {
    return std::chrono::duration_cast<std::chrono::seconds>(tp.time_since_epoch()).count();
  }

  std::chrono::system_clock::time_point fromUnix(std::int64_t seconds) {
    return std::chrono::system_clock::time_point{std::chrono::seconds{seconds}};
  }

  std::string caldavServerUrl(const CalendarConfig::Account& account) {
    if (account.provider == "icloud") {
      return kICloudCalDavServerUrl;
    }
    if (account.provider == "custom") {
      return account.serverUrl;
    }
    return {};
  }

  std::vector<CalendarSource> sourcesFromCollections(const std::vector<calendar::CalDavCollection>& collections) {
    std::vector<CalendarSource> sources;
    sources.reserve(collections.size());
    for (const calendar::CalDavCollection& collection : collections) {
      if (collection.id.empty()) {
        continue;
      }
      sources.push_back({
          .id = collection.id,
          .name = collection.name,
      });
    }
    return sources;
  }

  std::string secretString(const calendar::CalendarCredentialStore::Secret& value) {
    if (!value) {
      return {};
    }
    const auto bytes = value->bytes();
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  }

  // The failure of a password or token lookup that didn't return one.
  calendar::SyncFailure credentialFailure(security::SecretStoreStatus status, CalendarCredentialSource source) {
    switch (status) {
    case security::SecretStoreStatus::Cancelled:
      return calendar::SyncFailure::Cancelled;
    case security::SecretStoreStatus::Unavailable:
    case security::SecretStoreStatus::DeniedOrLocked:
      // A locked keyring is fixed by unlocking it (Retry); an unreadable password file in the account's settings.
      return source == CalendarCredentialSource::File ? calendar::SyncFailure::Credentials
                                                      : calendar::SyncFailure::CredentialsLocked;
    case security::SecretStoreStatus::Success: // found, but empty
    case security::SecretStoreStatus::NotFound:
    case security::SecretStoreStatus::BackendError:
      return calendar::SyncFailure::Credentials;
    }
    return calendar::SyncFailure::Credentials;
  }

  // Whether this process can read the file at path, as libcurl must to load a client certificate or key.
  bool isReadableFile(const std::string& path) { return !path.empty() && ::access(path.c_str(), R_OK) == 0; }

} // namespace

struct CalendarService::VdirWorker : std::enable_shared_from_this<CalendarService::VdirWorker> {
  struct Request {
    std::string accountId;
    bool android = false;
    std::string displayName;
    std::string color;
    std::vector<std::string> configuredCalendars;
    std::filesystem::path rootPath;
    std::chrono::system_clock::time_point windowStart;
    std::chrono::system_clock::time_point windowEnd;
    std::function<void(FolderRead read)> callback;
  };

  VdirWorker() = default;
  ~VdirWorker() { stop(); }

  bool enqueue(Request request) {
    {
      std::scoped_lock lock(mutex);
      if (stopping) {
        return false;
      }
      requests.push_back(std::move(request));
      slots.spawn([this](std::size_t slot) { workerLoop(slot, stopSource.get_token()); });
    }
    cv.notify_one();
    return true;
  }

  void deliver(Request request, FolderRead read) {
    const std::weak_ptr<VdirWorker> weak = weak_from_this();
    DeferredCall::callLater([weak, cb = std::move(request.callback), read = std::move(read)] mutable {
      const auto state = weak.lock();
      if (!state || !state->accepting()) {
        return;
      }
      cb(std::move(read));
    });
  }

  void stop() {
    stopSource.request_stop();
    {
      std::scoped_lock lock(mutex);
      stopping = true;
      requests.clear();
    }
    cv.notify_all();
    slots.joinAll();
  }

private:
  [[nodiscard]] bool accepting() const {
    std::scoped_lock lock(mutex);
    return !stopping;
  }

  static FolderRead readAndroid(const Request& request, const std::stop_token& stopToken) {
    if (!process::commandExists("droiduin")) {
      return {.failure = calendar::SyncFailure::NotFound};
    }
    const auto said = process::runSyncWithTimeoutAndOutputLimit(
        {"droiduin", "calendar", "export"}, kAndroidTimeout, kMaxAndroidBytes
    );
    auto found = said.exitCode == 0 ? calendar::parseAndroidCalendars(said.out) : std::nullopt;
    if (!found.has_value()) {
      kLog.warn("calendars of Android apps for {}: {}", request.accountId, said.err);
      return {.failure = calendar::SyncFailure::InvalidResponse};
    }
    FolderRead read{.watchedPaths = {found->databases}};
    if (found->calendars.empty()) {
      read.failure = calendar::SyncFailure::NoCalendars;
      return read;
    }
    for (const auto& each : found->calendars) {
      read.sources.push_back(each.source);
    }
    const auto selected = calendar::selectedCalendarSourceIds(read.sources, request.configuredCalendars);
    for (const auto& each : found->calendars) {
      if (!std::ranges::contains(selected, each.source.id)) {
        continue;
      }
      calendar::ICalParseControl control{.stopToken = stopToken};
      auto result = calendar::parseICalEvents(each.ics, request.windowStart, request.windowEnd, control);
      if (result.status != calendar::ICalParseStatus::Complete) {
        kLog.warn("calendar {} of Android apps for {} is not read whole", each.source.id, request.accountId);
      }
      for (CalendarEvent& event : result.events) {
        event.calendarId = each.source.id;
        event.calendarName = each.source.name;
        event.colorHex = request.color.empty() ? each.colorHex : request.color;
        read.events.push_back(std::move(event));
      }
    }
    return read;
  }

  void workerLoop(std::size_t slot, std::stop_token stopToken) {
    while (true) {
      Request request;
      {
        std::unique_lock lock(mutex);
        if (!cv.wait_for(lock, IdleWorkerSlots::kIdleExit, [this, &stopToken]() {
              return stopping || stopToken.stop_requested() || !requests.empty();
            })) {
          slots.exited(slot);
          return;
        }
        if (stopping || stopToken.stop_requested()) {
          return;
        }
        request = std::move(requests.front());
        requests.pop_front();
      }

      if (request.android) {
        FolderRead read = readAndroid(request, stopToken);
        if (!stopToken.stop_requested()) {
          deliver(std::move(request), std::move(read));
        }
        continue;
      }

      std::error_code ec;
      if (!std::filesystem::exists(request.rootPath, ec) || !std::filesystem::is_directory(request.rootPath, ec)) {
        kLog.warn(
            "vdir account {} path does not exist or is not a directory: {}", request.accountId,
            request.rootPath.string()
        );
        deliver(std::move(request), {.failure = calendar::SyncFailure::NotFound});
        continue;
      }

      auto collections = calendar::discoverVdirCollections(request.rootPath);
      if (collections.empty()) {
        kLog.warn("vdir account {} found no calendar collections in {}", request.accountId, request.rootPath.string());
        const auto rootPath = request.rootPath;
        deliver(std::move(request), {.failure = calendar::SyncFailure::NoCalendars, .watchedPaths = {rootPath}});
        continue;
      }

      std::vector<CalendarSource> sources;
      sources.reserve(collections.size());
      std::vector<std::filesystem::path> watchedPaths;
      watchedPaths.reserve(collections.size() + 1);
      watchedPaths.push_back(request.rootPath);

      for (const auto& col : collections) {
        sources.push_back({
            .id = col.id,
            .name = col.name,
        });
        watchedPaths.push_back(col.path);
      }

      const std::vector<std::string> selectedIds =
          calendar::selectedCalendarSourceIds(sources, request.configuredCalendars);
      std::erase_if(collections, [&](const calendar::VdirCollection& col) {
        return !std::ranges::contains(selectedIds, col.id);
      });

      std::vector<CalendarEvent> allEvents;
      std::size_t remainingEvents = kMaxVdirEventsPerAccount;
      for (auto& col : collections) {
        if (stopToken.stop_requested()) {
          return;
        }
        if (!request.displayName.empty() && collections.size() == 1) {
          col.name = request.displayName;
        }
        if (!request.color.empty()) {
          col.colorHex = request.color;
        }
        auto events =
            calendar::loadVdirCollectionEvents(col, request.windowStart, request.windowEnd, remainingEvents, stopToken);
        allEvents.insert(
            allEvents.end(), std::make_move_iterator(events.begin()), std::make_move_iterator(events.end())
        );
      }

      if (stopToken.stop_requested()) {
        return;
      }

      deliver(
          std::move(request),
          {
              .sources = std::move(sources),
              .calendars = std::move(collections),
              .watchedPaths = std::move(watchedPaths),
              .events = std::move(allEvents),
          }
      );
    }
  }

  mutable std::mutex mutex;
  std::condition_variable cv;
  std::deque<Request> requests;
  bool stopping = false;
  std::stop_source stopSource;
  IdleWorkerSlots slots{1, "dsk-calendar"};
};

CalendarService::CalendarService(
    ConfigService& configService, HttpClient& httpClient, security::SecretStore& secretStore,
    security::StorageKeyProvider& storageKeyProvider, DirectoryWatcher& dirs, NotificationManager* notifications
)
    : m_configService(configService), m_httpClient(httpClient), m_notifications(notifications), m_oauth(httpClient),
      m_google(httpClient), m_credentials(secretStore), m_storageKeyProvider(storageKeyProvider), m_caldav(httpClient),
      m_dirs(dirs), m_vdirWorker(std::make_shared<VdirWorker>()), m_androidWorker(std::make_shared<VdirWorker>()) {}

CalendarService::~CalendarService() {
  m_alive.reset(); // no answer from a worker may run from here on
  for (const auto& [path, id] : m_watchedVdirPaths) {
    m_dirs.unwatch(id);
  }
}

void CalendarService::initialize() {
  m_activeConfig = calendarSettings(m_configService.config());
  loadLastSynced();
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.changed<CalendarConfig>(); }, [this] { onConfigReload(); },
      "calendar"
  );
  m_credentials.setChangeCallback([this] {
    // A Google account's authorization may have changed (accountStatus).
    ++m_syncStatusRevision;
    notifyChanged();
    if (m_credentialChangeCallback) {
      m_credentialChangeCallback();
    }
  });
  m_initialized = true;
  syncCachePersistence();
  initializeCredentials();
  updateVdirWatches();
}

void CalendarService::syncCachePersistence() {
  if (!m_initialized) {
    return;
  }

  m_cacheKey.reset();
  invalidateCacheWrites();
  m_cacheWritable = false;
  setCachePersistenceState(CachePersistenceState::Opening, m_cacheMigrationPending);
  if (m_storageKeyProvider.state() == security::StorageKeyState::Ready) {
    auto key = m_storageKeyProvider.deriveKey(security::StorageKeyPurpose::CalendarEvents);
    if (!key.has_value()) {
      setCachePersistenceState(CachePersistenceState::BackendError, m_cacheMigrationPending);
      return;
    }
    m_cacheKey = std::make_shared<const security::SecureKey>(std::move(*key));
    loadCache();
    return;
  }

  CachePersistenceState state = CachePersistenceState::BackendError;
  switch (m_storageKeyProvider.state()) {
  case security::StorageKeyState::Opening:
    state = CachePersistenceState::Opening;
    break;
  case security::StorageKeyState::Unavailable:
    state = CachePersistenceState::Unavailable;
    break;
  case security::StorageKeyState::Cancelled:
    state = CachePersistenceState::Cancelled;
    break;
  case security::StorageKeyState::DeniedOrLocked:
    state = CachePersistenceState::DeniedOrLocked;
    break;
  case security::StorageKeyState::MissingKey:
    state = CachePersistenceState::MissingKey;
    break;
  case security::StorageKeyState::Ready:
  case security::StorageKeyState::BackendError:
    break;
  }
  setCachePersistenceState(state, m_cacheMigrationPending);
}

void CalendarService::invalidateCacheWrites() { ++m_cacheWriteGate->generation; }

void CalendarService::retryCachePersistence() { m_storageKeyProvider.retry(); }

void CalendarService::clearEncryptedCacheForRecovery(std::function<void(bool cleared)> done) {
  m_cacheKey.reset();
  invalidateCacheWrites();
  m_cacheWritable = false;
  SharedWorker::instance().post<bool>(
      m_alive,
      [path = cacheFilePath()] {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        return !ec;
      },
      [this, generation = m_cacheWriteGate->generation.load(), done = std::move(done)](bool cleared) {
        if (!cleared) {
          kLog.warn("failed to remove encrypted calendar cache during recovery");
        }
        // A key change while the delete ran owns the state now.
        if (m_cacheWriteGate->generation == generation) {
          setCachePersistenceState(
              cleared ? CachePersistenceState::Opening : CachePersistenceState::BackendError, m_cacheMigrationPending
          );
        }
        done(cleared);
      }
  );
}

bool CalendarService::hasEncryptedCache() const {
  std::error_code ec;
  const bool exists = std::filesystem::exists(cacheFilePath(), ec);
  return !ec && exists;
}

calendar::CredentialMigration CalendarService::credentialMigration() {
  calendar::CredentialMigration migration;
  migration.complete = m_configService.stateBool(kSecurityMigrationOwner, kCalendarCredentialMigration).value_or(false);
  if (migration.complete) {
    return migration;
  }

  for (const CalendarConfig::Account& account : m_activeConfig.accounts) {
    const auto append = [this, &migration, &account](std::string_view legacyName, calendar::CredentialKind kind) {
      const auto value = m_configService.stateString(kCredentialOwner, account.id + std::string(legacyName));
      if (value.has_value() && !value->empty()) {
        migration.credentials.push_back({
            .accountId = account.id,
            .kind = kind,
            .value = security::SecureBuffer{std::string_view(*value)},
        });
      }
    };
    if (account.credentialSource == CalendarCredentialSource::SecretService) {
      append("_password", calendar::CredentialKind::Password);
    }
    append("_refresh_token", calendar::CredentialKind::RefreshToken);
  }

  migration.finalize = [this] {
    if (!m_configService.clearStateOwner(kCredentialOwner)) {
      return false;
    }
    return m_configService.setStateBool(kSecurityMigrationOwner, kCalendarCredentialMigration, true);
  };
  return migration;
}

void CalendarService::initializeCredentials() {
  m_credentials.initialize(credentialMigration(), [this](security::SecretStoreStatus status) {
    m_credentialsInitialized = true;
    if (status != security::SecretStoreStatus::Success) {
      kLog.warn("calendar credential migration is pending");
    }
    if (m_activeConfig.enabled) {
      m_nextRefreshAt = std::chrono::steady_clock::now();
    }
    notifyChanged();
  });
}

void CalendarService::retryCredentialMigration() {
  m_credentials.retryMigration(credentialMigration(), [this](security::SecretStoreStatus status) {
    if (status == security::SecretStoreStatus::Success && m_activeConfig.enabled) {
      m_nextRefreshAt = std::chrono::steady_clock::now();
    }
    notifyChanged();
  });
}

CalendarService::ChangeCallbackId CalendarService::addChangeCallback(ChangeCallback callback) {
  if (!callback) {
    return 0;
  }
  const ChangeCallbackId id = m_nextCallbackId++;
  m_callbacks.emplace_back(id, std::move(callback));
  return id;
}

void CalendarService::removeChangeCallback(ChangeCallbackId callbackId) {
  if (callbackId == 0) {
    return;
  }
  std::erase_if(m_callbacks, [callbackId](const auto& entry) { return entry.first == callbackId; });
}

void CalendarService::notifyChanged() {
  for (auto& [id, callback] : m_callbacks) {
    (void)id;
    if (callback) {
      callback();
    }
  }
}

void CalendarService::notifyGoogleConnectFailure(const std::string& body) const {
  if (m_notifications == nullptr) {
    kLog.warn("google connect failure notification dropped: notification manager unavailable");
    return;
  }
  m_notifications->addInternal(
      {.appName = i18n::tr("notifications.internal.calendar"),
       .summary = i18n::tr("notifications.internal.calendar-google-connect-failed-title"),
       .body = body,
       .target = NoticeTarget::SettingsPage{"date-time"},
       .urgency = Urgency::Critical,
       .timeout = kDefaultNotificationTimeout * 2,
       .icon = "andromeda-glyph:calendar-x"}
  );
}

void CalendarService::notifyGoogleCredentialLocked() const {
  if (m_notifications == nullptr) {
    kLog.warn("locked calendar credential notification dropped: notification manager unavailable");
    return;
  }
  m_notifications->addInternal(
      {.appName = i18n::tr("notifications.internal.calendar"),
       .summary = i18n::tr("notifications.internal.calendar-credential-locked-title"),
       .body = i18n::tr("notifications.internal.calendar-credential-locked-body"),
       .target = NoticeTarget::SettingsPage{"date-time"},
       .timeout = kDefaultNotificationTimeout * 2,
       .icon = "andromeda-glyph:key"}
  );
}

void CalendarService::onConfigReload() {
  const CalendarConfig& next = calendarSettings(m_configService.config());
  if (next == m_activeConfig) {
    return;
  }
  m_activeConfig = next;
  if (m_refreshState == RefreshState::Running) {
    m_refreshState = RefreshState::Superseded;
    m_syncPhases.clear();
    ++m_syncStatusRevision;
  }
  loadLastSynced();
  updateVdirWatches();
  std::unordered_set<std::string> activeAccountIds;
  activeAccountIds.reserve(m_activeConfig.accounts.size());
  for (const CalendarConfig::Account& account : m_activeConfig.accounts) {
    activeAccountIds.insert(account.id);
  }
  m_credentials.retainAccounts(activeAccountIds);
  for (auto it = m_googleSessions.begin(); it != m_googleSessions.end();) {
    if (activeAccountIds.contains(it->first)) {
      ++it;
      continue;
    }
    util::secureWipe(it->second.accessToken);
    it = m_googleSessions.erase(it);
  }
  if (!m_activeConfig.enabled) {
    m_eventsByAccount.clear();
    m_snapshot = CalendarSnapshot{};
    notifyChanged();
    return;
  }
  // Re-sync soon after any account/config change.
  m_nextRefreshAt = std::chrono::steady_clock::now();
  notifyChanged();
}

int CalendarService::pollTimeoutMs() const {
  const auto now = std::chrono::steady_clock::now();

  int timeout = -1;
  const auto consider = [&](std::chrono::steady_clock::time_point when) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(when - now).count();
    const int clamped = ms < 0 ? 0 : static_cast<int>(std::min<std::int64_t>(ms, 60000));
    timeout = timeout < 0 ? clamped : std::min(timeout, clamped);
  };

  if (m_vdirDebouncePending) {
    consider(m_vdirDebounceUntil);
  }
  if (m_connect.state == ConnectState::Pending && !m_connect.inFlight) {
    consider(m_connect.nextPollAt);
  }
  if (m_credentialsInitialized && m_activeConfig.enabled && m_refreshState == RefreshState::Idle) {
    consider(m_nextRefreshAt);
  }
  return timeout;
}

void CalendarService::tick() {
  const auto now = std::chrono::steady_clock::now();

  if (m_vdirDebouncePending && now >= m_vdirDebounceUntil) {
    m_vdirDebouncePending = false;
    refreshFolders();
  }

  if (m_connect.state == ConnectState::Pending && !m_connect.inFlight && now >= m_connect.nextPollAt) {
    if (now >= m_connect.deadline) {
      kLog.warn("google connect timed out for account {}", m_connect.accountId);
      notifyGoogleConnectFailure(i18n::tr("notifications.internal.calendar-google-connect-timeout"));
      m_connect.state = ConnectState::Failed;
      notifyChanged();
    } else {
      pollConnect();
    }
  }

  if (m_credentialsInitialized && m_activeConfig.enabled && m_refreshState == RefreshState::Idle && now >= m_nextRefreshAt) {
    startRefresh();
  }
}

void CalendarService::onVdirEvent(const std::filesystem::path& path, DirectoryWatcher::Event event) {
  if (event == DirectoryWatcher::Event::Gone) {
    if (const auto it = m_watchedVdirPaths.find(path); it != m_watchedVdirPaths.end()) {
      m_dirs.unwatch(it->second);
      m_watchedVdirPaths.erase(it);
    }
  }
  m_vdirDebouncePending = true;
  m_vdirDebounceUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds{300};
}

void CalendarService::scheduleNextRefresh() { m_nextRefreshAt = std::chrono::steady_clock::now() + kRefreshInterval; }

void CalendarService::retrySoonIfUnreachable() {
  const bool unreachable = std::ranges::any_of(m_lastFailures, [](const auto& entry) {
    return entry.second == calendar::SyncFailure::Network || entry.second == calendar::SyncFailure::Timeout;
  });
  if (!unreachable) {
    m_retry.reset();
    return;
  }
  m_nextRefreshAt = std::min(m_nextRefreshAt, std::chrono::steady_clock::now() + m_retry.nextDelay());
}

void CalendarService::requestRefresh() {
  if (!m_activeConfig.enabled) {
    return;
  }
  m_retry.reset();
  m_nextRefreshAt = std::chrono::steady_clock::now();
  notifyChanged();
}

void CalendarService::startRefresh() {
  // Scheduled before the work starts: a refresh asked for meanwhile moves it to right after this one.
  scheduleNextRefresh();
  if (m_activeConfig.accounts.empty()) {
    return;
  }
  m_refreshState = RefreshState::Running;
  m_pendingAccounts = m_activeConfig.accounts.size();
  // CalDAV finds its calendars and Google authorizes before downloading; the others download at once.
  for (const CalendarConfig::Account& account : m_activeConfig.accounts) {
    m_syncPhases[account.id] = account.type == "caldav" || account.type == "google" ? AccountStatus::Phase::Connecting
                                                                                    : AccountStatus::Phase::Downloading;
  }
  ++m_syncStatusRevision;
  notifyChanged();
  for (const CalendarConfig::Account& account : m_activeConfig.accounts) {
    if (account.type == "caldav") {
      fetchCalDav(account);
    } else if (account.type == "google") {
      fetchGoogle(account);
    } else if (account.type == "ics") {
      fetchIcs(account);
    } else if (account.here()) {
      fetchVdir(account);
    } else {
      kLog.warn("unknown calendar account type '{}' for id {}", account.type, account.id);
      accountDone(account.id, calendar::SyncFailure::Configuration, {});
    }
  }
}

void CalendarService::accountDone(
    const std::string& accountId, calendar::SyncFailure failure, std::vector<CalendarEvent> events,
    const std::vector<std::string>& failedCalendars
) {
  if (m_refreshState == RefreshState::Superseded) {
    if (m_pendingAccounts > 0) {
      --m_pendingAccounts;
    }
    if (m_pendingAccounts == 0) {
      m_refreshState = RefreshState::Idle;
      notifyChanged();
    }
    return;
  }
  if (failure == calendar::SyncFailure::None) {
    kLog.debug("calendar account {} refreshed: {} event(s)", accountId, events.size());
    m_eventsByAccount[accountId] = std::move(events);
  } else if (!failedCalendars.empty()) {
    kLog.warn(
        "calendar account {}: {} calendar(s) failed; keeping their previously loaded events", accountId,
        failedCalendars.size()
    );
    auto& known = m_eventsByAccount[accountId];
    known = calendar::keepFailedCalendars(std::move(events), std::move(known), failedCalendars);
  } else {
    const auto it = m_eventsByAccount.find(accountId);
    const auto* status = failure == calendar::SyncFailure::Cancelled ? "was cancelled" : "failed";
    kLog.warn(
        "calendar account {} refresh {}; keeping {} previously loaded event(s)", accountId, status,
        it == m_eventsByAccount.end() ? 0 : it->second.size()
    );
  }
  m_syncPhases.erase(accountId);
  ++m_syncStatusRevision;
  recordSyncResult(accountId, failure);
  if (m_pendingAccounts > 0) {
    --m_pendingAccounts;
  }
  if (m_pendingAccounts == 0) {
    m_refreshState = RefreshState::Idle;
    rebuildSnapshot();
    saveCache();
    retrySoonIfUnreachable();
  }
  // Each account's status changes when it finishes, not only when the last one does.
  notifyChanged();
}

void CalendarService::recordSyncResult(const std::string& accountId, calendar::SyncFailure failure) {
  if (failure == calendar::SyncFailure::Cancelled) {
    return;
  }
  if (failure != calendar::SyncFailure::None) {
    m_lastFailures[accountId] = failure;
    return;
  }
  m_lastFailures.erase(accountId);
  const auto now = std::chrono::system_clock::now();
  m_lastSynced[accountId] = now;
  (void)m_configService.setStateString(kCalendarSyncOwner, accountId + "_last_synced", std::to_string(toUnix(now)));
}

CalendarService::AccountStatus CalendarService::accountStatus(const CalendarConfig::Account& account) const {
  AccountStatus status;
  if (const auto it = m_lastSynced.find(account.id); it != m_lastSynced.end()) {
    status.lastSynced = it->second;
  }
  const bool google = account.type == "google";
  // A Google account's stored authorization is known before any sync: when it was last looked up.
  if (google && m_credentials.refreshTokenLocked(account.id)) {
    status.failure = calendar::SyncFailure::CredentialsLocked;
  } else if (google && m_credentials.refreshTokenMissing(account.id)) {
    status.failure = calendar::SyncFailure::Credentials;
  } else if (const auto it = m_lastFailures.find(account.id); it != m_lastFailures.end()) {
    status.failure = it->second;
  }
  if (const auto it = m_syncPhases.find(account.id); it != m_syncPhases.end()) {
    status.phase = it->second;
  }
  if (status.failure == calendar::SyncFailure::CredentialsLocked) {
    status.action = AccountStatus::Action::Retry;
  } else if (
      google
      && calendar::kGoogleSignInOffered
      && (status.failure == calendar::SyncFailure::Credentials
          || status.failure == calendar::SyncFailure::Authentication)
  ) {
    status.action = AccountStatus::Action::Reconnect;
  }
  return status;
}

std::string CalendarService::accountStatusText(const CalendarConfig::Account& account) const {
  const AccountStatus status = accountStatus(account);
  if (status.phase.has_value()) {
    return i18n::tr(
        status.phase == AccountStatus::Phase::Connecting ? "calendar.sync.connecting" : "calendar.sync.downloading"
    );
  }
  if (status.failure.has_value()) {
    return i18n::tr(
        "calendar.sync.failed", "reason",
        i18n::tr(calendar::syncFailureMessageKey(*status.failure, account.type == "google"))
    );
  }
  if (status.lastSynced.has_value()) {
    return i18n::tr("calendar.sync.synced", "when", formatTimeAgo(*status.lastSynced));
  }
  return i18n::tr("calendar.sync.not-synced");
}

void CalendarService::setSyncPhase(const std::string& accountId, AccountStatus::Phase phase) {
  m_syncPhases[accountId] = phase;
  ++m_syncStatusRevision;
  notifyChanged();
}

void CalendarService::loadLastSynced() {
  m_lastSynced.clear();
  for (const CalendarConfig::Account& account : m_activeConfig.accounts) {
    const auto stored = m_configService.stateString(kCalendarSyncOwner, account.id + "_last_synced");
    if (!stored.has_value()) {
      continue;
    }
    try {
      m_lastSynced[account.id] = std::chrono::system_clock::time_point{std::chrono::seconds{std::stoll(*stored)}};
    } catch (const std::exception&) {
      kLog.debug("ignoring invalid last sync time for calendar account {}", account.id);
    }
  }
}

void CalendarService::rebuildSnapshot() {
  // Drop the sync status of accounts no longer configured.
  const auto unconfigured = [&](const auto& entry) {
    return !std::ranges::contains(m_activeConfig.accounts, entry.first, &CalendarConfig::Account::id);
  };
  const auto removed = std::erase_if(m_lastFailures, unconfigured) + std::erase_if(m_lastSynced, unconfigured);
  if (removed > 0) {
    ++m_syncStatusRevision;
  }
  // Drop cached events for accounts no longer configured.
  for (auto it = m_eventsByAccount.begin(); it != m_eventsByAccount.end();) {
    const bool stillConfigured =
        std::ranges::contains(m_activeConfig.accounts, it->first, &CalendarConfig::Account::id);
    it = stillConfigured ? std::next(it) : m_eventsByAccount.erase(it);
  }
  for (auto it = m_discoveredVdirPathsByAccount.begin(); it != m_discoveredVdirPathsByAccount.end();) {
    const bool stillConfigured =
        std::ranges::contains(m_activeConfig.accounts, it->first, &CalendarConfig::Account::id);
    it = stillConfigured ? std::next(it) : m_discoveredVdirPathsByAccount.erase(it);
  }
  std::erase_if(m_localCalendars, unconfigured);

  m_snapshot.events = calendar::mergeCalendarEvents(m_eventsByAccount, m_activeConfig.dedupeEvents);
  m_snapshot.valid = true;
}

void CalendarService::fetchCalDav(const CalendarConfig::Account& account) {
  const std::string serverUrl = caldavServerUrl(account);
  const std::string username = account.username;
  if (serverUrl.empty() || username.empty()) {
    kLog.warn("caldav account {} is missing server_url/username", account.id);
    accountDone(account.id, calendar::SyncFailure::Configuration, {});
    return;
  }

  std::shared_ptr<const HttpTlsClientCert> tls;
  if (!account.clientCertFile.empty() || !account.clientKeyFile.empty()) {
    // libcurl would only report an unreadable file as a failed connection.
    if (!isReadableFile(account.clientCertFile) || !isReadableFile(account.clientKeyFile)) {
      kLog.warn("caldav account {} client_cert_file or client_key_file is not readable", account.id);
      accountDone(account.id, calendar::SyncFailure::ClientCertificate, {});
      return;
    }
    auto material = std::make_shared<HttpTlsClientCert>();
    material->clientCertPath = account.clientCertFile;
    material->clientKeyPath = account.clientKeyFile;
    tls = std::move(material);
  }

  lookupCalDavPassword(
      account,
      [this, account, serverUrl, username,
       tls](security::SecretStoreStatus status, const calendar::CalendarCredentialStore::Secret& password) mutable {
        if (status != security::SecretStoreStatus::Success || !password || password->empty()) {
          if (status == security::SecretStoreStatus::NotFound) {
            kLog.warn("caldav account {} has no stored password", account.id);
          }
          accountDone(account.id, credentialFailure(status, account.credentialSource), {});
          return;
        }

        const auto now = std::chrono::system_clock::now();
        const std::string accountId = account.id;
        const std::string accountColor = account.color;
        const std::vector<std::string> selectedCalendars = account.calendars;
        const bool allowRedirectAuth = account.provider == "icloud";

        calendar::discoverCalDavCollections(
            m_httpClient, serverUrl, username, password, allowRedirectAuth, tls,
            [this, accountId, username, password, accountColor, selectedCalendars, allowRedirectAuth, tls,
             now](calendar::SyncFailure discoveryFailure, std::vector<calendar::CalDavCollection> collections) {
              if (discoveryFailure != calendar::SyncFailure::None) {
                accountDone(accountId, discoveryFailure, {});
                return;
              }
              setSyncPhase(accountId, AccountStatus::Phase::Downloading);

              const std::vector<CalendarSource> discoveredSources = sourcesFromCollections(collections);
              (void)m_configService.setStateString(
                  kCalendarDiscoveryOwner, accountId + "_calendars",
                  calendar::serializeCalendarSources(discoveredSources)
              );

              const std::vector<std::string> selectedIds =
                  calendar::selectedCalendarSourceIds(discoveredSources, selectedCalendars);
              std::erase_if(collections, [&](const calendar::CalDavCollection& collection) {
                return !std::ranges::contains(selectedIds, collection.id);
              });

              if (collections.empty()) {
                kLog.warn("caldav account {} has no selected calendars after discovery", accountId);
                accountDone(accountId, calendar::SyncFailure::NoCalendars, {});
                return;
              }

              struct FetchContext {
                CalendarService* service = nullptr;
                std::string accountId;
                std::size_t pending = 0;
                bool anyOk = false;
                calendar::SyncFailure firstFailure = calendar::SyncFailure::None;
                std::vector<std::string> failedCalendars;
                std::vector<CalendarEvent> events;
              };
              auto ctx = std::make_shared<FetchContext>();
              ctx->service = this;
              ctx->accountId = accountId;
              ctx->pending = collections.size();

              for (const calendar::CalDavCollection& collection : collections) {
                calendar::CalDavAccount caldav;
                caldav.url = collection.url;
                caldav.username = username;
                caldav.password = password;
                caldav.calendarName = collection.name;
                caldav.color = accountColor.empty() ? collection.color : accountColor;
                caldav.tls = tls;

                m_caldav.fetchEvents(
                    caldav, now - kWindowBefore, now + kWindowAfter, allowRedirectAuth,
                    [ctx, calendarId = collection.id,
                     calendarName = collection.name](calendar::SyncFailure failure, std::vector<CalendarEvent> events) {
                      if (failure == calendar::SyncFailure::None) {
                        ctx->anyOk = true;
                        for (CalendarEvent& event : events) {
                          event.calendarId = calendarId;
                        }
                        ctx->events.insert(
                            ctx->events.end(), std::make_move_iterator(events.begin()),
                            std::make_move_iterator(events.end())
                        );
                      } else {
                        kLog.warn("caldav account {}: calendar '{}' failed to load", ctx->accountId, Private{calendarName});
                        ctx->failedCalendars.push_back(calendarId);
                        if (ctx->firstFailure == calendar::SyncFailure::None) {
                          ctx->firstFailure = failure;
                        }
                      }
                      if (ctx->pending > 0) {
                        --ctx->pending;
                      }
                      if (ctx->pending == 0) {
                        if (!ctx->anyOk) {
                          ctx->failedCalendars.clear();
                        }
                        ctx->service->accountDone(
                            ctx->accountId, ctx->firstFailure, std::move(ctx->events), ctx->failedCalendars
                        );
                      }
                    }
                );
              }
            }
        );
      }
  );
}

void CalendarService::lookupCalDavPassword(
    const CalendarConfig::Account& account, calendar::CalendarCredentialStore::LookupCallback callback
) {
  if (account.credentialSource == CalendarCredentialSource::SecretService) {
    m_credentials.lookupPassword(account.id, std::move(callback));
    return;
  }

  calendar::CredentialFileResult result = calendar::readCredentialFile(account.passwordFile);
  if (result.status == calendar::CredentialFileStatus::Success) {
    callback(security::SecretStoreStatus::Success, std::make_shared<security::SecureBuffer>(std::move(result.value)));
    return;
  }

  switch (result.status) {
  case calendar::CredentialFileStatus::NotFound:
    kLog.warn("caldav account {} password_file does not exist", account.id);
    callback(security::SecretStoreStatus::NotFound, {});
    return;
  case calendar::CredentialFileStatus::PermissionDenied:
    kLog.warn("caldav account {} password_file is not readable", account.id);
    callback(security::SecretStoreStatus::DeniedOrLocked, {});
    return;
  case calendar::CredentialFileStatus::Invalid:
    kLog.warn("caldav account {} password_file is empty, invalid, or too large", account.id);
    callback(security::SecretStoreStatus::BackendError, {});
    return;
  case calendar::CredentialFileStatus::IoError:
    kLog.warn("caldav account {} password_file could not be read", account.id);
    callback(security::SecretStoreStatus::BackendError, {});
    return;
  case calendar::CredentialFileStatus::Success:
    break;
  }
  callback(security::SecretStoreStatus::BackendError, {});
}

void CalendarService::fetchIcs(const CalendarConfig::Account& account) {
  std::string url = account.serverUrl;
  if (url.empty()) {
    kLog.warn("ics account {} is missing server_url", account.id);
    accountDone(account.id, calendar::SyncFailure::Configuration, {});
    return;
  }

  const std::string accountId = account.id;
  const std::string displayName = account.displayName;
  const std::string colorHex = account.color;

  // Normalize webcal:// (and webcals://) so libcurl accepts it; scheme match is case-insensitive.
  auto iEqualsPrefix = [](std::string_view s, std::string_view prefix) {
    if (s.size() < prefix.size()) {
      return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
      if (std::tolower(static_cast<unsigned char>(s[i])) != prefix[i]) {
        return false;
      }
    }
    return true;
  };
  if (iEqualsPrefix(url, "webcal://")) {
    url.replace(0, std::string_view("webcal").size(), "https");
  } else if (iEqualsPrefix(url, "webcals://")) {
    url.replace(0, std::string_view("webcals").size(), "https");
  }

  HttpRequest req;
  req.url = url;
  req.followRedirects = true;
  req.headers.emplace_back("Accept: text/calendar, */*;q=0.5");

  m_httpClient.request(req, [this, accountId, displayName, colorHex](HttpResponse resp) {
    if (!resp.transportOk || resp.status != 200) {
      kLog.warn("failed to fetch ics for account {}: http status {}", accountId, resp.status);
      accountDone(accountId, calendar::syncFailureFromResponse(resp), {});
      return;
    }

    calendar::ICalParseControl control{};
    const auto now = std::chrono::system_clock::now();
    auto result = calendar::parseICalEvents(resp.body, now - kWindowBefore, now + kWindowAfter, control);
    for (auto& event : result.events) {
      event.calendarName = displayName;
      if (event.colorHex.empty() && !colorHex.empty()) {
        event.colorHex = colorHex;
      }
    }

    switch (result.status) {
    case calendar::ICalParseStatus::Complete:
      accountDone(accountId, calendar::SyncFailure::None, std::move(result.events));
      return;
    case calendar::ICalParseStatus::Cancelled:
      kLog.warn("iCalendar parsing was cancelled for id {}", accountId);
      accountDone(accountId, calendar::SyncFailure::Cancelled, {});
      return;
    case calendar::ICalParseStatus::InvalidCalendar:
      kLog.warn("The URL for {} returned an invalid ICS calendar", accountId);
      break;
    case calendar::ICalParseStatus::WorkBudgetExceeded:
      kLog.warn("iCalendar recurrence expansion exceeded the work limit for id {}", accountId);
      break;
    }
    accountDone(accountId, calendar::SyncFailure::InvalidResponse, {});
  });
}

void CalendarService::updateVdirWatches() {
  std::unordered_set<std::string> desired;
  if (m_activeConfig.enabled) {
    for (const CalendarConfig::Account& account : m_activeConfig.accounts) {
      if (!account.here()) {
        continue;
      }
      std::error_code ec;
      if (account.type == "vdir") {
        const std::filesystem::path rootPath =
            account.path.empty() ? calendar::defaultVdirPath() : std::filesystem::path(account.path);
        if (!std::filesystem::exists(rootPath, ec) || !std::filesystem::is_directory(rootPath, ec)) {
          continue;
        }
        desired.insert(rootPath.lexically_normal().string());
      }
      if (auto it = m_discoveredVdirPathsByAccount.find(account.id); it != m_discoveredVdirPathsByAccount.end()) {
        for (const auto& p : it->second) {
          if (std::filesystem::is_directory(p, ec)) {
            desired.insert(p.lexically_normal().string());
          }
        }
      }
    }
  }

  // Drop watches no longer desired
  for (auto it = m_watchedVdirPaths.begin(); it != m_watchedVdirPaths.end();) {
    if (!desired.contains(it->first.string())) {
      m_dirs.unwatch(it->second);
      it = m_watchedVdirPaths.erase(it);
    } else {
      ++it;
    }
  }

  for (const auto& pathStr : desired) {
    const std::filesystem::path path(pathStr);
    if (m_watchedVdirPaths.contains(path)) {
      continue;
    }
    const auto id = m_dirs.watch(path, [this, path](DirectoryWatcher::Event event, const std::string&,
                                                    const std::string&) { onVdirEvent(path, event); });
    if (id >= 0) {
      m_watchedVdirPaths.emplace(path, id);
    }
  }
}

bool CalendarService::readFolder(const CalendarConfig::Account& account, std::function<void(FolderRead read)> done) {
  const auto now = std::chrono::system_clock::now();
  // Android's answer may take seconds; an edit's read of a folder never stands in line behind it.
  const auto& worker = account.type == "android" ? m_androidWorker : m_vdirWorker;
  return worker
      && worker->enqueue({
          .accountId = account.id,
          .android = account.type == "android",
          .displayName = account.displayName,
          .color = account.color,
          .configuredCalendars = account.calendars,
          .rootPath = account.path.empty() ? calendar::defaultVdirPath() : std::filesystem::path(account.path),
          .windowStart = now - kWindowBefore,
          .windowEnd = now + kWindowAfter,
          .callback = std::move(done),
      });
}

void CalendarService::keepFolder(const std::string& accountId, FolderRead& read) {
  if (read.failure == calendar::SyncFailure::None) {
    (void)m_configService.setStateString(
        kCalendarDiscoveryOwner, accountId + "_calendars", calendar::serializeCalendarSources(read.sources)
    );
  } else if (read.failure == calendar::SyncFailure::NoCalendars) {
    // The folder was read and holds nothing: events kept from before are gone from it.
    m_eventsByAccount[accountId].clear();
  }
  m_localCalendars[accountId] = std::move(read.calendars);
  // A read that failed names no folders; the old ones tell when to read again.
  if (!read.watchedPaths.empty() || read.failure == calendar::SyncFailure::None) {
    m_discoveredVdirPathsByAccount[accountId] = std::move(read.watchedPaths);
  }
  updateVdirWatches();
}

void CalendarService::fetchVdir(const CalendarConfig::Account& account) {
  const bool queued = readFolder(account, [this, accountId = account.id](FolderRead read) {
    keepFolder(accountId, read);
    accountDone(accountId, read.failure, std::move(read.events));
  });
  if (!queued) {
    accountDone(account.id, calendar::SyncFailure::Cancelled, {});
  }
}

void CalendarService::refreshFolders(std::function<void()> done, Changed changed) {
  if (!m_activeConfig.enabled) {
    if (done) {
      done();
    }
    return;
  }
  // Runs `done` when the last read lets go of it.
  const std::shared_ptr<void> finished(nullptr, [this, alive = std::weak_ptr(m_alive), done = std::move(done)](void*) {
    if (alive.expired()) {
      return;
    }
    rebuildSnapshot();
    saveCache();
    notifyChanged();
    if (done) {
      done();
    }
  });
  for (const CalendarConfig::Account& account : m_activeConfig.accounts) {
    if (!account.here() || (changed == Changed::Files && account.type != "vdir")) {
      continue;
    }
    (void)readFolder(account, [this, account, finished](FolderRead read) {
      // The account may have been removed or pointed elsewhere since.
      if (!m_activeConfig.enabled || !std::ranges::contains(m_activeConfig.accounts, account)) {
        return;
      }
      keepFolder(account.id, read);
      if (read.failure == calendar::SyncFailure::None) {
        m_eventsByAccount[account.id] = std::move(read.events);
      }
      recordSyncResult(account.id, read.failure);
      ++m_syncStatusRevision;
    });
  }
}

std::vector<calendar::VdirCollection> CalendarService::localCalendars() const {
  std::vector<calendar::VdirCollection> out;
  for (const auto& [accountId, calendars] : m_localCalendars) {
    out.insert(out.end(), calendars.begin(), calendars.end());
  }
  return out;
}

const CalendarEvent* CalendarService::localEvent(
    const std::string& id, std::optional<std::chrono::system_clock::time_point> occurrence
) const {
  for (const auto& [accountId, events] : m_eventsByAccount) {
    const auto it = std::ranges::find_if(events, [&](const CalendarEvent& event) {
      return event.id == id && event.occurrence == occurrence && !event.path.empty();
    });
    if (it != events.end()) {
      return &*it;
    }
  }
  return nullptr;
}

void CalendarService::addEvent(calendar::EventDraft draft, const std::filesystem::path& folder, EditCallback done) {
  calendar::EventEdit edit{.kind = calendar::EventEdit::Kind::Add, .path = folder, .draft = std::move(draft)};
  const auto calendars = localCalendars();
  if (edit.path.empty()) {
    if (!calendars.empty()) {
      edit.path = calendars.front().path;
    }
  } else if (!std::ranges::contains(calendars, edit.path, &calendar::VdirCollection::path)) {
    done({.status = calendar::EditStatus::NoCalendar});
    return;
  }
  if (!edit.path.empty()) {
    editEvent(std::move(edit), std::move(done));
    return;
  }
  if (!m_activeConfig.accounts.empty() && !m_activeConfig.enabled) {
    done({.status = calendar::EditStatus::NoCalendar}); // calendars are turned off
    return;
  }
  // The first event on this computer: it gets a calendar, which Settings lists as an account.
  const auto local = std::ranges::find(m_activeConfig.accounts, "vdir", &CalendarConfig::Account::type);
  const bool known = local != m_activeConfig.accounts.end();
  if (known && !m_localCalendars.contains(local->id)) {
    // Not read yet, right after the start.
    refreshFolders(
        [this, id = local->id, draft = std::move(edit.draft), done = std::move(done)]() mutable {
          if (m_localCalendars.contains(id)) {
            addEvent(std::move(draft), {}, std::move(done));
          } else {
            done({.status = calendar::EditStatus::FileError});
          }
        },
        Changed::Files
    );
    return;
  }
  const std::filesystem::path root =
      known && !local->path.empty() ? std::filesystem::path(local->path) : calendar::defaultVdirPath();
  const std::filesystem::path personal = root / "personal";
  edit.path = personal;
  SharedWorker::instance().post<bool>(
      m_alive,
      [personal, name = i18n::tr("calendar.personal")] {
        return calendar::makeCalendarFolder(personal, name, kLocalCalendarColor);
      },
      [this, known, edit = std::move(edit), done = std::move(done)](bool made) mutable {
        if (!made
            || (!known
                && !m_configService.setOverrides({
                    {{"calendar", "enabled"}, true},
                    {{"calendar", "account", kLocalAccountId, "type"}, std::string("vdir")},
                    {{"calendar", "account", kLocalAccountId, "name"}, i18n::tr("calendar.personal")},
                }))) {
          done({.status = calendar::EditStatus::FileError});
          return;
        }
        editEvent(std::move(edit), std::move(done));
      }
  );
}

void CalendarService::readLocalEvent(
    const calendar::EventEdit& edit, std::function<void(std::optional<calendar::EventDraft> draft)> done
) {
  SharedWorker::instance().post<std::optional<calendar::EventDraft>>(
      m_alive,
      [path = edit.path, id = edit.id, occurrence = edit.occurrence] {
        return calendar::readEventFile(path, id, occurrence);
      },
      std::move(done)
  );
}

void CalendarService::editEvent(calendar::EventEdit edit, EditCallback done) {
  SharedWorker::instance().post<calendar::EventEditResult>(
      m_alive, [edit = std::move(edit)] { return calendar::runEventEdit(edit, std::chrono::system_clock::now()); },
      [this, done = std::move(done)](calendar::EventEditResult result) mutable {
        if (result.status != calendar::EditStatus::Done || result.changes.empty()) {
          done(result);
          return;
        }
        m_redo.clear();
        m_undo.push_back(result.changes);
        if (m_undo.size() > kMaxUndo) {
          m_undo.erase(m_undo.begin());
        }
        refreshFolders([done = std::move(done), result = std::move(result)] { done(result); }, Changed::Files);
      }
  );
}

void CalendarService::undoEdit(EditCallback done) { replayEdit(m_undo, m_redo, std::move(done)); }

void CalendarService::redoEdit(EditCallback done) { replayEdit(m_redo, m_undo, std::move(done)); }

void CalendarService::replayEdit(
    std::vector<std::vector<calendar::FileChange>>& from, std::vector<std::vector<calendar::FileChange>>& to,
    EditCallback done
) {
  if (from.empty()) {
    done({.status = calendar::EditStatus::NothingToUndo});
    return;
  }
  auto changes = calendar::reversed(std::move(from.back()));
  from.pop_back();
  // Out of `from` while the disk works, so that a second undo takes the step before this one.
  const std::size_t position = from.size();
  SharedWorker::instance().post<calendar::EditStatus>(
      m_alive, [changes] { return calendar::applyChanges(changes); },
      [this, &from, &to, position, changes, done = std::move(done)](calendar::EditStatus status) mutable {
        if (status == calendar::EditStatus::FileError) {
          // Nothing was written and the disk may take it later. A changed file never matches the step again: that one
          // goes, or it would stand in the way of every older one.
          const auto at = from.begin() + static_cast<std::ptrdiff_t>(std::min(position, from.size()));
          from.insert(at, calendar::reversed(changes));
        }
        if (status != calendar::EditStatus::Done) {
          done({.status = status});
          return;
        }
        to.push_back(changes);
        refreshFolders(
            [done = std::move(done), changes = std::move(changes)] { done({.changes = changes}); }, Changed::Files
        );
      }
  );
}

void CalendarService::refreshGoogleToken(
    const std::string& accountId, std::function<void(calendar::SyncFailure, std::string)> cb
) {
  m_credentials.lookupRefreshToken(
      accountId,
      [this, accountId, cb = std::move(cb)](
          security::SecretStoreStatus status, const calendar::CalendarCredentialStore::Secret& storedRefreshToken
      ) mutable {
        if (status == security::SecretStoreStatus::DeniedOrLocked) {
          if (!m_googleCredentialLockedNotificationShown) {
            m_googleCredentialLockedNotificationShown = true;
            notifyGoogleCredentialLocked();
          }
        } else if (!m_credentials.anyRefreshTokenLocked()) {
          m_googleCredentialLockedNotificationShown = false;
        }
        if (status != security::SecretStoreStatus::Success) {
          switch (status) {
          case security::SecretStoreStatus::NotFound:
            kLog.warn("google account {} has no stored refresh token; reconnect required", accountId);
            break;
          case security::SecretStoreStatus::Unavailable:
            kLog.warn(
                "google account {} refresh token is unavailable because Secret Service is unavailable", accountId
            );
            break;
          case security::SecretStoreStatus::Cancelled:
            kLog.debug("google account {} refresh token lookup was cancelled", accountId);
            break;
          case security::SecretStoreStatus::DeniedOrLocked:
            kLog.warn("google account {} refresh token is locked or access was denied", accountId);
            break;
          case security::SecretStoreStatus::BackendError:
            kLog.warn("google account {} refresh token lookup failed", accountId);
            break;
          case security::SecretStoreStatus::Success:
            break;
          }
          cb(credentialFailure(status, CalendarCredentialSource::SecretService), {});
          return;
        }
        if (!storedRefreshToken || storedRefreshToken->empty()) {
          kLog.warn("google account {} has an empty refresh token; reconnect required", accountId);
          m_credentials.eraseRefreshToken(accountId, [](security::SecretStoreStatus) {});
          cb(calendar::SyncFailure::Credentials, {});
          return;
        }
        std::string refreshToken = secretString(storedRefreshToken);
        m_oauth.refresh(
            refreshToken,
            [this, accountId, cb = std::move(cb)](bool ok, bool invalidGrant, calendar::OAuthTokens tokens) mutable {
              if (!ok) {
                if (invalidGrant) {
                  kLog.warn("google account {} refresh token rejected; reconnect required", accountId);
                  clearGoogleSession(accountId);
                  m_credentials.eraseRefreshToken(accountId, [](security::SecretStoreStatus) {});
                }
                // Without a rejected grant, the token broker couldn't be reached or answered with an error.
                cb(invalidGrant ? calendar::SyncFailure::Authentication : calendar::SyncFailure::Network, {});
                return;
              }
              storeGoogleTokens(
                  accountId, std::move(tokens),
                  [this, accountId, cb = std::move(cb)](security::SecretStoreStatus storeStatus) mutable {
                    if (storeStatus != security::SecretStoreStatus::Success) {
                      clearGoogleSession(accountId);
                      cb(credentialFailure(storeStatus, CalendarCredentialSource::SecretService), {});
                      return;
                    }
                    cb(calendar::SyncFailure::None, m_googleSessions[accountId].accessToken);
                  }
              );
            }
        );
        util::secureWipe(refreshToken);
      }
  );
}

void CalendarService::googleFetchWithToken(
    const std::string& accountId, const std::string& accessToken, bool allowRefreshRetry
) {
  setSyncPhase(accountId, AccountStatus::Phase::Downloading);
  const auto now = std::chrono::system_clock::now();
  m_google.fetchEvents(
      accessToken, now - kWindowBefore, now + kWindowAfter,
      [this, accountId, allowRefreshRetry](
          calendar::SyncFailure failure, std::vector<CalendarEvent> events,
          const std::vector<std::string>& failedCalendars
      ) {
        if (failure == calendar::SyncFailure::Authentication && allowRefreshRetry) {
          refreshGoogleToken(
              accountId, [this, accountId](calendar::SyncFailure refreshFailure, const std::string& newToken) {
                if (refreshFailure != calendar::SyncFailure::None) {
                  accountDone(accountId, refreshFailure, {});
                } else {
                  googleFetchWithToken(accountId, newToken, false);
                }
              }
          );
          return;
        }
        accountDone(accountId, failure, std::move(events), failedCalendars);
      }
  );
}

void CalendarService::fetchGoogle(const CalendarConfig::Account& account) {
  const std::string id = account.id;
  const auto session = m_googleSessions.find(id);
  const bool valid = session != m_googleSessions.end()
      && !session->second.accessToken.empty()
      && session->second.expiry > std::chrono::system_clock::now() + std::chrono::seconds{60};
  if (valid) {
    googleFetchWithToken(id, session->second.accessToken, true);
  } else {
    refreshGoogleToken(id, [this, id](calendar::SyncFailure failure, const std::string& token) {
      if (failure != calendar::SyncFailure::None) {
        accountDone(id, failure, {});
      } else {
        googleFetchWithToken(id, token, false);
      }
    });
  }
}

void CalendarService::connectGoogleAccount(const std::string& accountId, const std::string& activationToken) {
  const auto it = std::ranges::find_if(m_activeConfig.accounts, [&](const CalendarConfig::Account& a) {
    return a.id == accountId && a.type == "google";
  });
  if (it == m_activeConfig.accounts.end()) {
    kLog.warn("connectGoogleAccount: no google account with id {}", accountId);
    notifyGoogleConnectFailure(
        i18n::tr("notifications.internal.calendar-google-connect-missing-account", "account", accountId)
    );
    return;
  }

  m_connect.state = ConnectState::Pending;
  const std::uint64_t generation = ++m_connect.generation;
  m_connect.accountId = accountId;
  m_connect.inFlight = true;
  m_connect.pollToken.clear();
  notifyChanged();

  m_oauth.start([this, accountId, activationToken,
                 generation](bool ok, calendar::GoogleOAuthBroker::StartResult result) {
    if (m_connect.generation != generation) {
      return;
    }
    m_connect.inFlight = false;
    if (!ok) {
      kLog.warn("google oauth start failed for account {}", accountId);
      if (result.httpStatus == 429) {
        notifyGoogleConnectFailure(i18n::tr("notifications.internal.calendar-google-connect-rate-limited"));
      } else if (result.httpStatus > 0) {
        notifyGoogleConnectFailure(
            i18n::tr("notifications.internal.calendar-google-connect-start-http", "status", result.httpStatus)
        );
      } else {
        notifyGoogleConnectFailure(i18n::tr("notifications.internal.calendar-google-connect-start-failed"));
      }
      m_connect.state = ConnectState::Failed;
      notifyChanged();
      return;
    }
    m_connect.pollToken = result.pollToken;
    const int expiresIn = result.expiresIn > 0 ? result.expiresIn : 600;
    m_connect.deadline = std::chrono::steady_clock::now() + std::chrono::seconds{expiresIn};
    m_connect.nextPollAt = std::chrono::steady_clock::now() + kConnectPollInterval;
    if (!net::openInBrowser(result.authUrl, activationToken)) {
      kLog.warn("failed to open browser for google consent; url logged at debug");
      kLog.debug("google consent url: {}", result.authUrl);
      notifyGoogleConnectFailure(i18n::tr("notifications.internal.calendar-google-connect-browser-failed"));
    }
    notifyChanged();
  });
}

void CalendarService::saveCalDavAccount(
    const std::string& accountId, CalendarCredentialSource credentialSource, const std::string& passwordFile,
    std::string password, ConfigMutation persistConfig, CredentialOperationCallback callback
) {
  if (!persistConfig || !callback) {
    return;
  }

  if (credentialSource == CalendarCredentialSource::File) {
    util::secureWipe(password);
    if (passwordFile.empty()
        || !std::filesystem::path(passwordFile).is_absolute()
        || calendar::readCredentialFile(passwordFile).status != calendar::CredentialFileStatus::Success) {
      callback(CredentialOperationResult::FileError);
      return;
    }
    callback(persistConfig() ? CredentialOperationResult::Success : CredentialOperationResult::ConfigError);
    return;
  }

  if (password.empty()) {
    m_credentials.lookupPassword(
        accountId,
        [persistConfig = std::move(persistConfig), callback = std::move(callback)](
            security::SecretStoreStatus status, const calendar::CalendarCredentialStore::Secret& passwordValue
        ) mutable {
          if (status != security::SecretStoreStatus::Success || !passwordValue || passwordValue->empty()) {
            callback(
                status == security::SecretStoreStatus::Success ? CredentialOperationResult::MissingCredential
                                                               : operationResult(status)
            );
            return;
          }
          callback(persistConfig() ? CredentialOperationResult::Success : CredentialOperationResult::ConfigError);
        }
    );
    return;
  }

  auto newPassword = std::make_shared<security::SecureBuffer>(security::SecureBuffer::take(password));
  m_credentials.lookupPassword(
      accountId,
      [this, accountId, newPassword = std::move(newPassword), persistConfig = std::move(persistConfig),
       callback = std::move(callback)](
          security::SecretStoreStatus lookupStatus, calendar::CalendarCredentialStore::Secret oldPassword
      ) mutable {
        if (lookupStatus != security::SecretStoreStatus::Success
            && lookupStatus != security::SecretStoreStatus::NotFound) {
          callback(operationResult(lookupStatus));
          return;
        }
        m_credentials.storePassword(
            accountId, std::move(*newPassword),
            [this, accountId, oldPassword = std::move(oldPassword), persistConfig = std::move(persistConfig),
             callback = std::move(callback)](security::SecretStoreStatus storeStatus) mutable {
              if (storeStatus != security::SecretStoreStatus::Success) {
                callback(operationResult(storeStatus));
                return;
              }
              if (persistConfig()) {
                callback(CredentialOperationResult::Success);
                return;
              }

              const auto cleanupDone = [callback = std::move(callback)](security::SecretStoreStatus cleanupStatus) {
                const bool cleaned = cleanupStatus == security::SecretStoreStatus::Success
                    || cleanupStatus == security::SecretStoreStatus::NotFound;
                callback(cleaned ? CredentialOperationResult::ConfigError : CredentialOperationResult::CleanupError);
              };
              if (oldPassword) {
                m_credentials.storePassword(
                    accountId, security::SecureBuffer(oldPassword->bytes()), std::move(cleanupDone)
                );
              } else {
                m_credentials.erasePassword(accountId, std::move(cleanupDone));
              }
            }
        );
      }
  );
}

void CalendarService::deleteAccount(
    const std::string& accountId, ConfigMutation removeConfig, CredentialOperationCallback callback
) {
  if (!removeConfig || !callback) {
    return;
  }
  const auto account = std::ranges::find(m_activeConfig.accounts, accountId, &CalendarConfig::Account::id);
  if (account == m_activeConfig.accounts.end()) {
    callback(CredentialOperationResult::ConfigError);
    return;
  }
  if (account->type == "caldav" && account->credentialSource == CalendarCredentialSource::File) {
    clearGoogleSession(accountId);
    callback(removeConfig() ? CredentialOperationResult::Success : CredentialOperationResult::ConfigError);
    return;
  }
  m_credentials.eraseAccount(
      accountId,
      [this, accountId, removeConfig = std::move(removeConfig),
       callback = std::move(callback)](security::SecretStoreStatus status) mutable {
        if (status != security::SecretStoreStatus::Success && status != security::SecretStoreStatus::NotFound) {
          callback(operationResult(status));
          return;
        }
        clearGoogleSession(accountId);
        callback(removeConfig() ? CredentialOperationResult::Success : CredentialOperationResult::ConfigError);
      }
  );
}

void CalendarService::pollConnect() {
  m_connect.inFlight = true;
  const std::string accountId = m_connect.accountId;
  const std::uint64_t generation = m_connect.generation;
  m_oauth.poll(
      m_connect.pollToken,
      [this, accountId, generation](calendar::GoogleOAuthBroker::PollStatus status, calendar::OAuthTokens tokens) {
        if (m_connect.generation != generation) {
          return;
        }
        m_connect.inFlight = false;
        if (m_connect.accountId != accountId) {
          return; // a newer flow superseded this one
        }
        using PollStatus = calendar::GoogleOAuthBroker::PollStatus;
        switch (status) {
        case PollStatus::Pending:
          m_connect.nextPollAt = std::chrono::steady_clock::now() + kConnectPollInterval;
          break;
        case PollStatus::Complete:
          if (tokens.refreshToken.empty()) {
            notifyGoogleConnectFailure(i18n::tr("notifications.internal.calendar-google-connect-result-failed"));
            m_connect.state = ConnectState::Failed;
            notifyChanged();
            break;
          }
          m_connect.inFlight = true;
          storeGoogleTokens(
              accountId, std::move(tokens), [this, accountId, generation](security::SecretStoreStatus storeStatus) {
                if (m_connect.generation != generation) {
                  return;
                }
                m_connect.inFlight = false;
                if (m_connect.accountId != accountId) {
                  return;
                }
                if (storeStatus != security::SecretStoreStatus::Success) {
                  clearGoogleSession(accountId);
                  notifyGoogleConnectFailure(
                      i18n::tr("notifications.internal.calendar-google-connect-credential-store-failed")
                  );
                  m_connect.state = ConnectState::Failed;
                  notifyChanged();
                  return;
                }
                m_connect.state = ConnectState::Success;
                m_nextRefreshAt = std::chrono::steady_clock::now();
                notifyChanged();
              }
          );
          break;
        case PollStatus::Expired:
          notifyGoogleConnectFailure(i18n::tr("notifications.internal.calendar-google-connect-expired"));
          m_connect.state = ConnectState::Failed;
          notifyChanged();
          break;
        case PollStatus::Error:
          notifyGoogleConnectFailure(i18n::tr("notifications.internal.calendar-google-connect-result-failed"));
          m_connect.state = ConnectState::Failed;
          notifyChanged();
          break;
        }
      }
  );
}

void CalendarService::storeGoogleTokens(
    const std::string& accountId, calendar::OAuthTokens tokens,
    std::function<void(security::SecretStoreStatus)> callback
) {
  const bool hasRefreshToken = !tokens.refreshToken.empty();
  security::SecureBuffer refreshToken;
  if (hasRefreshToken) {
    refreshToken = security::SecureBuffer::take(tokens.refreshToken);
  }
  auto retainAccessToken = [this, accountId, tokens = std::move(tokens),
                            callback = std::move(callback)](security::SecretStoreStatus status) mutable {
    if (status == security::SecretStoreStatus::Success) {
      clearGoogleSession(accountId);
      m_googleSessions.insert_or_assign(
          accountId, GoogleSession{.accessToken = std::move(tokens.accessToken), .expiry = tokens.expiry}
      );
    }
    if (callback) {
      callback(status);
    }
  };

  if (!hasRefreshToken) {
    retainAccessToken(security::SecretStoreStatus::Success);
    return;
  }
  m_credentials.storeRefreshToken(accountId, std::move(refreshToken), std::move(retainAccessToken));
}

void CalendarService::clearGoogleSession(const std::string& accountId) {
  const auto it = m_googleSessions.find(accountId);
  if (it == m_googleSessions.end()) {
    return;
  }
  util::secureWipe(it->second.accessToken);
  m_googleSessions.erase(it);
}

CalendarService::CredentialOperationResult CalendarService::operationResult(security::SecretStoreStatus status) {
  switch (status) {
  case security::SecretStoreStatus::Success:
    return CredentialOperationResult::Success;
  case security::SecretStoreStatus::NotFound:
    return CredentialOperationResult::MissingCredential;
  case security::SecretStoreStatus::Unavailable:
    return CredentialOperationResult::Unavailable;
  case security::SecretStoreStatus::Cancelled:
    return CredentialOperationResult::Cancelled;
  case security::SecretStoreStatus::DeniedOrLocked:
    return CredentialOperationResult::DeniedOrLocked;
  case security::SecretStoreStatus::BackendError:
    return CredentialOperationResult::BackendError;
  }
  return CredentialOperationResult::BackendError;
}

std::filesystem::path CalendarService::cacheFilePath() {
  const std::string cache = xdg::cacheHome();
  const std::filesystem::path base = cache.empty() ? std::filesystem::path("/tmp") : std::filesystem::path(cache);
  return base / "andromeda" / "shell" / "calendar" / "events.enc";
}

std::filesystem::path CalendarService::legacyCacheFilePath() {
  std::filesystem::path path = cacheFilePath();
  path.replace_filename("events.json");
  return path;
}

void CalendarService::loadCache() {
  SharedWorker::instance().post<std::optional<CacheLoad>>(
      m_alive,
      [path = cacheFilePath(), legacyPath = legacyCacheFilePath(), key = m_cacheKey, gate = m_cacheWriteGate,
       generation = m_cacheWriteGate->generation.load()]() -> std::optional<CacheLoad> {
        if (gate->generation != generation) {
          return std::nullopt;
        }
        return readCacheFiles(path, legacyPath, *key);
      },
      [this, key = m_cacheKey, generation = m_cacheWriteGate->generation.load()](std::optional<CacheLoad> load) {
        // A key reset or recovery after this load owns the state now.
        if (!load.has_value() || m_cacheKey != key || m_cacheWriteGate->generation != generation) {
          return;
        }
        if (load->events.has_value() && m_activeConfig.enabled) {
          // An account read since the start is newer than the cache; only the others come from it.
          const std::size_t known = m_eventsByAccount.size();
          m_eventsByAccount.merge(*load->events);
          if (m_eventsByAccount.size() > known) {
            rebuildSnapshot();
            notifyChanged();
          }
        }
        if (load->encryptedWritten) {
          m_storageKeyProvider.noteEncryptedDataExists();
        }
        m_cacheWritable = load->state == CachePersistenceState::Ready;
        setCachePersistenceState(load->state, load->migrationPending.value_or(m_cacheMigrationPending));
      }
  );
}

CalendarService::CacheLoad CalendarService::readCacheFiles(
    const std::filesystem::path& path, const std::filesystem::path& legacyPath, const security::SecureKey& key
) {
  using State = CachePersistenceState;
  if (!calendar::cache::secureExisting(path)) {
    kLog.warn("failed to secure encrypted calendar cache");
    return {.state = State::BackendError};
  }
  const auto encrypted = calendar::cache::readEncrypted(path, key, kMaxCacheBytes);
  if (encrypted.status == security::EncryptedReadStatus::Success) {
    auto events = decodeCache(encrypted.plaintext);
    if (!events.has_value()) {
      return {.state = State::RecoveryRequired};
    }
    std::error_code ec;
    const bool legacyExists = std::filesystem::exists(legacyPath, ec);
    if (ec) {
      return {.events = std::move(events), .state = State::BackendError};
    }
    if (legacyExists && (!std::filesystem::remove(legacyPath, ec) || ec)) {
      kLog.warn("failed to remove plaintext calendar cache after authenticated encrypted reload");
      return {.events = std::move(events), .state = State::BackendError, .migrationPending = true};
    }
    return {.events = std::move(events), .state = State::Ready, .migrationPending = false};
  }
  if (encrypted.status != security::EncryptedReadStatus::NotFound) {
    kLog.warn("failed to authenticate or read encrypted calendar cache");
    return {
        .state = encrypted.status == security::EncryptedReadStatus::IoError ? State::BackendError
                                                                            : State::RecoveryRequired
    };
  }

  if (!calendar::cache::secureExisting(legacyPath)) {
    kLog.warn("failed to secure plaintext calendar cache before migration");
    return {.state = State::BackendError};
  }
  const auto legacy = calendar::cache::readLegacy(legacyPath, kMaxCacheBytes);
  if (legacy.status == calendar::cache::LegacyReadStatus::NotFound) {
    return {.state = State::Ready, .migrationPending = false};
  }
  auto events = legacy.status == calendar::cache::LegacyReadStatus::Success ? decodeCache(legacy.contents)
                                                                             : std::nullopt;
  if (!events.has_value()) {
    kLog.warn("failed to read plaintext calendar cache for encryption");
    return {.state = State::BackendError, .migrationPending = true};
  }

  const std::string_view contents(reinterpret_cast<const char*>(legacy.contents.data()), legacy.contents.size());
  if (!calendar::cache::writeEncrypted(path, contents, key)) {
    kLog.warn("failed to encrypt plaintext calendar cache");
    return {.events = std::move(events), .state = State::BackendError, .migrationPending = true};
  }

  std::error_code ec;
  if (!std::filesystem::remove(legacyPath, ec) || ec) {
    kLog.warn("failed to remove plaintext calendar cache after encryption");
    return {
        .events = std::move(events), .state = State::BackendError, .migrationPending = true, .encryptedWritten = true
    };
  }
  return {.events = std::move(events), .state = State::Ready, .migrationPending = false, .encryptedWritten = true};
}

std::optional<CalendarService::EventsByAccount> CalendarService::decodeCache(std::span<const std::uint8_t> contents) {
  try {
    const std::string_view json(reinterpret_cast<const char*>(contents.data()), contents.size());
    const auto j = nlohmann::json::parse(json);
    EventsByAccount parsed;
    for (const auto& item : j.at("events")) {
      CalendarEvent event;
      event.id = item.value("id", std::string{});
      event.title = item.value("title", std::string{});
      event.calendarId = item.value("calendar_id", std::string{});
      event.calendarName = item.value("calendar", std::string{});
      event.colorHex = item.value("color", std::string{});
      event.location = item.value("location", std::string{});
      event.url = event_link::resolveEventLink(event.location, {}, item.value("url", std::string{}));
      event.webUrl = event_link::resolveEventLink({}, {}, item.value("web_url", std::string{}));
      event.start = fromUnix(item.value("start", std::int64_t{0}));
      event.end = fromUnix(item.value("end", std::int64_t{0}));
      event.allDay = item.value("all_day", false);
      event.declined = item.value("declined", false);
      event.path = item.value("path", std::string{});
      if (const auto occurrence = item.find("occurrence"); occurrence != item.end()) {
        event.occurrence = fromUnix(occurrence->get<std::int64_t>());
      }
      // A missing key means the source said nothing; an empty array means "explicitly no reminder".
      if (const auto reminders = item.find("reminders"); reminders != item.end() && reminders->is_array()) {
        auto leads = reminders->get<std::vector<std::int32_t>>();
        // Normalize on read so a hand-edited or corrupted cache cannot inflate the fired set.
        calendar::normalizeReminderLeads(leads);
        event.reminderLeadSeconds = std::move(leads);
      }
      const std::string account = item.value("account", std::string{});
      parsed[account].push_back(std::move(event));
    }
    return parsed;
  } catch (const std::exception& e) {
    kLog.warn("failed to load calendar cache: {}", e.what());
    return std::nullopt;
  }
}

void CalendarService::saveCache() {
  if (!m_cacheWritable || !m_cacheKey || m_cachePersistenceState != CachePersistenceState::Ready) {
    return;
  }

  nlohmann::json events = nlohmann::json::array();
  for (const auto& [accountId, accountEvents] : m_eventsByAccount) {
    for (const CalendarEvent& event : accountEvents) {
      events.push_back({
          {"account", accountId},
          {"id", event.id},
          {"title", event.title},
          {"calendar_id", event.calendarId},
          {"calendar", event.calendarName},
          {"color", event.colorHex},
          {"location", event.location},
          {"url", event.url},
          {"web_url", event.webUrl},
          {"start", toUnix(event.start)},
          {"end", toUnix(event.end)},
          {"all_day", event.allDay},
          {"declined", event.declined},
          {"path", event.path},
      });
      if (event.occurrence.has_value()) {
        events.back()["occurrence"] = toUnix(*event.occurrence);
      }
      if (event.reminderLeadSeconds.has_value()) {
        events.back()["reminders"] = *event.reminderLeadSeconds;
      }
    }
  }

  // The write encrypts the whole cache: it runs on SharedWorker, whose one thread keeps cache jobs in order.
  SharedWorker::instance().post<std::optional<bool>>(
      m_alive,
      [path = cacheFilePath(), contents = jsonText(nlohmann::json{{"events", std::move(events)}}), key = m_cacheKey,
       gate = m_cacheWriteGate, generation = m_cacheWriteGate->generation.load()]() -> std::optional<bool> {
        if (gate->generation != generation) {
          return std::nullopt;
        }
        return calendar::cache::writeEncrypted(path, contents, *key);
      },
      [this, key = m_cacheKey](std::optional<bool> written) {
        if (!written.has_value()) {
          return;
        }
        if (*written) {
          m_storageKeyProvider.noteEncryptedDataExists();
          return;
        }
        kLog.warn("failed to write encrypted calendar cache");
        // A lock or key change while the write ran owns the state now.
        if (m_cacheKey == key) {
          m_cacheWritable = false;
          setCachePersistenceState(CachePersistenceState::BackendError, m_cacheMigrationPending);
        }
      }
  );
}

void CalendarService::setCachePersistenceState(CachePersistenceState state, bool migrationPending) {
  if (m_cachePersistenceState == state && m_cacheMigrationPending == migrationPending) {
    return;
  }
  m_cachePersistenceState = state;
  m_cacheMigrationPending = migrationPending;
  if (m_credentialChangeCallback) {
    m_credentialChangeCallback();
  }
}
