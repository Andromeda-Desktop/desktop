#pragma once

#include "calendar/caldav_client.h"
#include "calendar/calendar_credential_store.h"
#include "calendar/calendar_settings.h"
#include "calendar/calendar_types.h"
#include "calendar/google_client.h"
#include "calendar/google_oauth.h"
#include "calendar/local_events.h"
#include "calendar/sync_failure.h"
#include "calendar/vdir_reader.h"
#include "core/files/directory_watcher.h"
#include "protocols/backoff.h"
#include "security/storage_key_provider.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <poll.h>
#include <set>
#include <span>
#include <string>
#include <vector>

class ConfigService;
class HttpClient;
class NotificationManager;
namespace security {
  class SecretStore;
}

// Background service that syncs configured online calendars (CalDAV directly, Google via the
// api.noctalia.dev OAuth broker) and exposes a merged event snapshot. Events in calendars on this
// computer (folders of .ics files) can be added, changed and removed. Modeled on
// WeatherService: timer-driven via pollTimeoutMs()/tick(), durable credentials come from the
// account's explicit source, and an encrypted disk cache provides last-known-good data across
// restarts and network failures.
class CalendarService {
public:
  using ChangeCallback = std::function<void()>;
  using ChangeCallbackId = std::uint64_t;
  enum class ConnectState : std::uint8_t { Idle, Pending, Success, Failed };
  enum class CachePersistenceState : std::uint8_t {
    Opening,
    Ready,
    Unavailable,
    Cancelled,
    DeniedOrLocked,
    MissingKey,
    RecoveryRequired,
    BackendError,
  };
  enum class CredentialOperationResult : std::uint8_t {
    Success,
    MissingCredential,
    Unavailable,
    Cancelled,
    DeniedOrLocked,
    BackendError,
    FileError,
    ConfigError,
    CleanupError,
  };
  using ConfigMutation = std::function<bool()>;
  using CredentialOperationCallback = std::function<void(CredentialOperationResult)>;

  CalendarService(
      ConfigService& configService, HttpClient& httpClient, security::SecretStore& secretStore,
      security::StorageKeyProvider& storageKeyProvider, DirectoryWatcher& dirs,
      NotificationManager* notifications = nullptr
  );
  ~CalendarService();

  void initialize();
  [[nodiscard]] ChangeCallbackId addChangeCallback(ChangeCallback callback);
  void removeChangeCallback(ChangeCallbackId callbackId);
  void setCredentialChangeCallback(ChangeCallback callback) { m_credentialChangeCallback = std::move(callback); }

  [[nodiscard]] int pollTimeoutMs() const;
  void tick();

  [[nodiscard]] bool enabled() const noexcept { return m_activeConfig.enabled; }
  [[nodiscard]] bool hasData() const noexcept { return m_snapshot.valid; }
  [[nodiscard]] const CalendarSnapshot& snapshot() const noexcept { return m_snapshot; }

  using EditCallback = std::function<void(const calendar::EventEditResult& result)>;
  // The calendars on this computer that take events, in their order.
  [[nodiscard]] std::vector<calendar::VdirCollection> localCalendars() const;
  // The event with this id in a calendar on this computer; nullptr when there is none.
  [[nodiscard]] const CalendarEvent*
  localEvent(const std::string& id, std::optional<std::chrono::system_clock::time_point> occurrence) const;
  // Adds the event to `folder` (VdirCollection::path). An empty folder means the first calendar on this computer,
  // which is made when there is none. `done` runs on the main loop, after the snapshot shows the change.
  void addEvent(calendar::EventDraft draft, const std::filesystem::path& folder, EditCallback done);
  // The event as a form shows it, read from its file; nullopt when it is gone.
  void
  readLocalEvent(const calendar::EventEdit& edit, std::function<void(std::optional<calendar::EventDraft> draft)> done);
  // Changes or removes localEvent(), as `edit` says.
  void editEvent(calendar::EventEdit edit, EditCallback done);
  // Take back the last edit, or make it again. Refused when another program wrote the file since; a step the disk
  // refused can be tried again.
  void undoEdit(EditCallback done);
  void redoEdit(EditCallback done);
  [[nodiscard]] bool canUndoEdit() const noexcept { return !m_undo.empty(); }
  [[nodiscard]] bool canRedoEdit() const noexcept { return !m_redo.empty(); }

  // Start the Google OAuth Connect flow for a configured google account (opens a browser).
  void connectGoogleAccount(const std::string& accountId, const std::string& activationToken = {});
  void saveCalDavAccount(
      const std::string& accountId, CalendarCredentialSource credentialSource, const std::string& passwordFile,
      std::string password, ConfigMutation persistConfig, CredentialOperationCallback callback
  );
  void deleteAccount(const std::string& accountId, ConfigMutation removeConfig, CredentialOperationCallback callback);
  void retryCredentialMigration();
  void syncCachePersistence();
  void retryCachePersistence();
  // Deletes the encrypted cache on SharedWorker, after any queued save; `done` gets the result on the main loop.
  void clearEncryptedCacheForRecovery(std::function<void(bool cleared)> done);
  // Schedule an immediate sync (used after saving CalDAV credentials).
  void requestRefresh();
  [[nodiscard]] ConnectState connectState() const noexcept { return m_connect.state; }
  [[nodiscard]] const std::string& connectingAccountId() const noexcept { return m_connect.accountId; }
  [[nodiscard]] calendar::CredentialState credentialState() const noexcept { return m_credentials.state(); }
  [[nodiscard]] bool credentialMigrationPending() const noexcept { return m_credentials.migrationPending(); }
  [[nodiscard]] bool hasMissingRefreshTokens() const { return m_credentials.anyRefreshTokenMissing(); }
  // What an account's Settings row shows, the same way for every account type: why its sync is failing and
  // what fixes it, or when it last synced.
  struct AccountStatus {
    enum class Action : std::uint8_t {
      Edit,      // in the account's settings
      Retry,     // once the keyring holding its credentials is unlocked
      Reconnect, // a Google account's authorization
    };
    enum class Phase : std::uint8_t {
      Connecting,  // finding the calendars, or authorizing
      Downloading, // the events
    };
    // While the account syncs.
    std::optional<Phase> phase;
    // Why its last sync failed.
    std::optional<calendar::SyncFailure> failure;
    std::optional<std::chrono::system_clock::time_point> lastSynced;
    Action action = Action::Edit;
  };
  [[nodiscard]] AccountStatus accountStatus(const CalendarConfig::Account& account) const;
  // The status as one line, as the account's Settings row shows it.
  [[nodiscard]] std::string accountStatusText(const CalendarConfig::Account& account) const;
  // Changes whenever an account's status does, so a view can refresh only then.
  [[nodiscard]] std::uint64_t syncStatusRevision() const noexcept { return m_syncStatusRevision; }
  [[nodiscard]] CachePersistenceState cachePersistenceState() const noexcept { return m_cachePersistenceState; }
  [[nodiscard]] bool cacheMigrationPending() const noexcept { return m_cacheMigrationPending; }
  [[nodiscard]] bool hasEncryptedCache() const;

private:
  struct ConnectFlow {
    ConnectState state = ConnectState::Idle;
    std::string accountId;
    std::string pollToken;
    bool inFlight = false;
    std::uint64_t generation = 0;
    std::chrono::steady_clock::time_point deadline;
    std::chrono::steady_clock::time_point nextPollAt;
  };

  void onConfigReload();
  void notifyChanged();
  void startRefresh();
  // A failure keeps the events the account had: all of them, or those of `failedCalendars` when the others synced.
  void accountDone(
      const std::string& accountId, calendar::SyncFailure failure, std::vector<CalendarEvent> events,
      const std::vector<std::string>& failedCalendars = {}
  );
  // Records the account's latest failure, or its last successful sync.
  void recordSyncResult(const std::string& accountId, calendar::SyncFailure failure);
  void loadLastSynced();
  void setSyncPhase(const std::string& accountId, AccountStatus::Phase phase);
  void rebuildSnapshot();
  void scheduleNextRefresh();
  // A server that could not be reached is tried again sooner: the network is often not back yet after a resume.
  void retrySoonIfUnreachable();

  void fetchCalDav(const CalendarConfig::Account& account);
  void lookupCalDavPassword(
      const CalendarConfig::Account& account, calendar::CalendarCredentialStore::LookupCallback callback
  );
  void fetchIcs(const CalendarConfig::Account& account);
  void fetchVdir(const CalendarConfig::Account& account);
  // What one read of a folder account found: the calendars its events come from, and the folders to watch.
  struct FolderRead {
    calendar::SyncFailure failure = calendar::SyncFailure::None;
    std::vector<CalendarSource> sources;
    std::vector<calendar::VdirCollection> calendars;
    std::vector<std::filesystem::path> watchedPaths;
    std::vector<CalendarEvent> events;
  };
  // Reads the account's folder on the worker. `done` is not called when the service goes away first.
  bool readFolder(const CalendarConfig::Account& account, std::function<void(FolderRead read)> done);
  void keepFolder(const std::string& accountId, FolderRead& read);
  // Reads the calendars on this computer again without asking any server, then calls `done`.
  // Files: an edit here, which never changes what Android apps share.
  enum class Changed : std::uint8_t { Anything, Files };
  void refreshFolders(std::function<void()> done = {}, Changed changed = Changed::Anything);
  // Applies `changes` and moves them from one history to the other.
  void replayEdit(
      std::vector<std::vector<calendar::FileChange>>& from, std::vector<std::vector<calendar::FileChange>>& to,
      EditCallback done
  );
  void updateVdirWatches();
  void onVdirEvent(const std::filesystem::path& path, DirectoryWatcher::Event event);
  void fetchGoogle(const CalendarConfig::Account& account);
  void refreshGoogleToken(
      const std::string& accountId, std::function<void(calendar::SyncFailure failure, std::string accessToken)> cb
  );
  void googleFetchWithToken(const std::string& accountId, const std::string& accessToken, bool allowRefreshRetry);
  void pollConnect();
  void notifyGoogleConnectFailure(const std::string& body) const;
  void notifyGoogleCredentialLocked() const;
  void initializeCredentials();
  [[nodiscard]] calendar::CredentialMigration credentialMigration();
  void storeGoogleTokens(
      const std::string& accountId, calendar::OAuthTokens tokens,
      std::function<void(security::SecretStoreStatus)> callback
  );
  void clearGoogleSession(const std::string& accountId);
  [[nodiscard]] static CredentialOperationResult operationResult(security::SecretStoreStatus status);

  using EventsByAccount = std::map<std::string, std::vector<CalendarEvent>>;
  // What one cache load found on disk; migrationPending nullopt keeps the current flag.
  struct CacheLoad {
    std::optional<EventsByAccount> events;
    CachePersistenceState state = CachePersistenceState::BackendError;
    std::optional<bool> migrationPending;
    bool encryptedWritten = false;
  };
  // Reads (and migrates) the cache on SharedWorker, after every queued save; the result applies on the main loop.
  void loadCache();
  [[nodiscard]] static CacheLoad readCacheFiles(
      const std::filesystem::path& path, const std::filesystem::path& legacyPath, const security::SecureKey& key
  );
  [[nodiscard]] static std::optional<EventsByAccount> decodeCache(std::span<const std::uint8_t> contents);
  void saveCache();
  void invalidateCacheWrites();
  [[nodiscard]] static std::filesystem::path cacheFilePath();
  [[nodiscard]] static std::filesystem::path legacyCacheFilePath();
  void setCachePersistenceState(CachePersistenceState state, bool migrationPending);

  ConfigService& m_configService;
  HttpClient& m_httpClient;
  NotificationManager* m_notifications = nullptr;
  CalendarConfig m_activeConfig;
  std::vector<std::pair<ChangeCallbackId, ChangeCallback>> m_callbacks;
  ChangeCallbackId m_nextCallbackId = 1;
  ChangeCallback m_credentialChangeCallback;

  calendar::GoogleOAuthBroker m_oauth;
  calendar::GoogleClient m_google;
  calendar::CalendarCredentialStore m_credentials;
  security::StorageKeyProvider& m_storageKeyProvider;
  // Shared with the cache write on SharedWorker.
  std::shared_ptr<const security::SecureKey> m_cacheKey;
  // A queued cache job runs only if no key reset or recovery came after it (invalidateCacheWrites). Every cache file
  // operation runs on the one SharedWorker queue, so a later job always sees the file an earlier one left.
  struct CacheWriteGate {
    std::atomic<std::uint64_t> generation = 0;
  };
  std::shared_ptr<CacheWriteGate> m_cacheWriteGate = std::make_shared<CacheWriteGate>();
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);

  struct GoogleSession {
    std::string accessToken;
    std::chrono::system_clock::time_point expiry;
  };
  std::map<std::string, GoogleSession> m_googleSessions;

  CalendarSnapshot m_snapshot;
  EventsByAccount m_eventsByAccount;
  static constexpr auto kRefreshInterval = std::chrono::minutes(15);
  std::chrono::steady_clock::time_point m_nextRefreshAt;
  retry::Backoff m_retry{std::chrono::seconds(30), kRefreshInterval};
  // Superseded: the config changed during the refresh; its replies drain without writing.
  enum class RefreshState : std::uint8_t { Idle, Running, Superseded };
  RefreshState m_refreshState = RefreshState::Idle;
  bool m_credentialsInitialized = false;
  bool m_initialized = false;
  bool m_cacheWritable = false;
  CachePersistenceState m_cachePersistenceState = CachePersistenceState::Opening;
  bool m_cacheMigrationPending = false;
  std::size_t m_pendingAccounts = 0;
  bool m_googleCredentialLockedNotificationShown = false;
  std::map<std::string, calendar::SyncFailure> m_lastFailures;
  std::map<std::string, std::chrono::system_clock::time_point> m_lastSynced;
  std::map<std::string, AccountStatus::Phase> m_syncPhases;
  std::uint64_t m_syncStatusRevision = 0;
  ConnectFlow m_connect;
  calendar::CalDavClient m_caldav;
  DirectoryWatcher& m_dirs;
  std::map<std::filesystem::path, DirectoryWatcher::WatchId> m_watchedVdirPaths;
  std::chrono::steady_clock::time_point m_vdirDebounceUntil;
  bool m_vdirDebouncePending = false;
  struct VdirWorker;
  std::shared_ptr<VdirWorker> m_vdirWorker;
  std::shared_ptr<VdirWorker> m_androidWorker;
  std::map<std::string, std::vector<std::filesystem::path>> m_discoveredVdirPathsByAccount;
  std::map<std::string, std::vector<calendar::VdirCollection>> m_localCalendars;
  std::vector<std::vector<calendar::FileChange>> m_undo;
  std::vector<std::vector<calendar::FileChange>> m_redo;
};
