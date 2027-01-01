#pragma once

#include "clipboard/clipboard_journal.h"
#include "core/latest_request.h"
#include "config/config_limits.h"
#include "core/text_clipboard.h"
#include "security/storage_key_provider.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <poll.h>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <variant>
#include <vector>

class WaylandConnection;
struct wl_registry;
struct wl_seat;

enum class ClipboardPersistenceState {
  Opening,
  Ready,
  Unavailable,
  Cancelled,
  DeniedOrLocked,
  MissingKey,
  RecoveryRequired,
  BackendError,
};

// Shares the bytes and overwrites them when the last owner lets go: any of them can be a password.
[[nodiscard]] std::shared_ptr<const std::vector<std::uint8_t>> wipedOnRelease(std::vector<std::uint8_t> bytes);

// Immutable clipboard bytes, shared by the history, the live selection, disk writes and thumbnail jobs.
class ClipboardBytes {
public:
  ClipboardBytes() = default;
  explicit ClipboardBytes(std::shared_ptr<const std::vector<std::uint8_t>> bytes) : m_bytes(std::move(bytes)) {}
  explicit ClipboardBytes(std::vector<std::uint8_t> bytes) : m_bytes(wipedOnRelease(std::move(bytes))) {}

  [[nodiscard]] bool empty() const { return size() == 0; }
  [[nodiscard]] std::size_t size() const { return m_bytes != nullptr ? m_bytes->size() : 0; }
  [[nodiscard]] const std::uint8_t* data() const { return m_bytes != nullptr ? m_bytes->data() : nullptr; }
  [[nodiscard]] const std::uint8_t* begin() const { return data(); }
  [[nodiscard]] const std::uint8_t* end() const { return data() + size(); }
  [[nodiscard]] std::span<const std::uint8_t> span() const { return {data(), size()}; }
  operator std::span<const std::uint8_t>() const { return span(); }
  [[nodiscard]] const std::shared_ptr<const std::vector<std::uint8_t>>& shared() const { return m_bytes; }
  [[nodiscard]] bool operator==(const ClipboardBytes& other) const {
    return m_bytes == other.m_bytes || std::ranges::equal(span(), other.span());
  }

private:
  std::shared_ptr<const std::vector<std::uint8_t>> m_bytes;
};

struct ClipboardEntry {
  std::string storageId;
  // Never null. Entries with the same list share it: a history holds thousands of entries and a few lists.
  std::shared_ptr<const std::vector<std::string>> mimeTypes = std::make_shared<const std::vector<std::string>>();
  std::string dataMimeType;
  ClipboardBytes data;
  std::size_t byteSize = 0;
  bool payloadLoaded = true;
  // The encrypted payload file holds `data` (written or queued); data never changes after capture.
  bool payloadOnDisk = false;
  std::string textPreview;
  std::chrono::system_clock::time_point capturedAt;
  std::chrono::steady_clock::time_point timestamp;
  bool pinned = false;
  // 64-bit BLAKE2b of `data` for dedup without a decrypt; 0 when unknown (manifests written before the hash).
  std::uint64_t contentHash = 0;

  [[nodiscard]] bool isImage() const;
  [[nodiscard]] bool isFiles() const; // copied files: data is a text/uri-list
};

struct DataControlOps {
  const char* managerInterfaceName = nullptr;

  void* (*bindManager)(wl_registry* registry, std::uint32_t name, std::uint32_t version) = nullptr;
  void (*destroyManager)(void* manager) = nullptr;

  void* (*getDataDevice)(void* manager, wl_seat* seat) = nullptr;
  void (*destroyDevice)(void* device) = nullptr;
  int (*addDeviceListener)(void* device, const void* listener, void* data) = nullptr;

  void* (*createDataSource)(void* manager) = nullptr;
  void (*destroySource)(void* source) = nullptr;
  int (*addSourceListener)(void* source, const void* listener, void* data) = nullptr;
  void (*sourceOffer)(void* source, const char* mimeType) = nullptr;

  void (*deviceSetSelection)(void* device, void* source) = nullptr;

  void (*destroyOffer)(void* offer) = nullptr;
  int (*addOfferListener)(void* offer, const void* listener, void* data) = nullptr;
  void (*offerReceive)(void* offer, const char* mimeType, int fd) = nullptr;
};

[[nodiscard]] const DataControlOps* extDataControlOps();
[[nodiscard]] const DataControlOps* wlrDataControlOps();

class ClipboardService : public TextClipboard {
public:
  using ChangeCallback = std::function<void()>;

  explicit ClipboardService(security::StorageKeyProvider& storageKeyProvider);
  ~ClipboardService() override;

  ClipboardService(const ClipboardService&) = delete;
  ClipboardService& operator=(const ClipboardService&) = delete;

  bool bind(void* manager, const DataControlOps* ops, wl_seat* seat);
  void cleanup();

  [[nodiscard]] bool isAvailable() const noexcept;
  [[nodiscard]] const std::deque<ClipboardEntry>& history() const noexcept;
  [[nodiscard]] std::uint64_t changeSerial() const noexcept;
  [[nodiscard]] ClipboardPersistenceState persistenceState() const noexcept;
  [[nodiscard]] bool persistenceMigrationPending() const noexcept;
  struct PollTicket {
    enum class Kind { Read, Write };
    Kind kind;
    std::uint64_t generation;
  };
  void addPollFds(std::vector<pollfd>& fds, std::vector<PollTicket>& tickets) const;
  // The poll source has to advertise an immediate timeout while this is set:
  // adoption is only flushed from dispatchPollEvents, and a NULL selection
  // leaves the service with no fd to wake on.
  [[nodiscard]] bool hasPendingOrphanAdopt() const noexcept;

  void syncPersistence();
  void retryPersistence();
  // Deletes the encrypted files on the storage worker; `done(cleared)` runs on the main loop.
  void clearEncryptedPersistenceForRecovery(std::function<void(bool)> done);
  [[nodiscard]] bool hasEncryptedPersistence() const;
  // True while a storage job (open, write, delete) has not delivered its result to the main loop.
  [[nodiscard]] bool persistenceBusy() const noexcept;
  // While one lives, loaded payloads stay in memory; when the last one goes, every payload that disk can give back is
  // evicted. It may outlive the service.
  class PayloadHold {
  public:
    PayloadHold() = default;
    PayloadHold(PayloadHold&&) noexcept = default;
    PayloadHold& operator=(PayloadHold&&) noexcept = default;

  private:
    friend class ClipboardService;
    explicit PayloadHold(std::shared_ptr<void> token) : m_token(std::move(token)) {}

    std::shared_ptr<void> m_token;
  };
  [[nodiscard]] PayloadHold holdPayloads();
  // Runs `done` with the entry once its payload is in memory: at once when it is loaded, otherwise later on the main
  // loop after a decrypt on the storage worker. nullptr when the entry is gone or its payload does not decrypt.
  // Callers guard their own lifetime. With no PayloadHold the payload is evicted when `done` returns.
  void withEntryPayload(const std::string& storageId, std::function<void(const ClipboardEntry*)> done);
  // The same data URI with the decrypt and base64 on the SharedWorker; `done` runs on the main loop.
  void imageDataUriAsync(const std::string& storageId, std::function<void(std::optional<std::string>)> done);
  // Writes an image entry to the exports directory on the storage worker; `done(path)` runs later on the main loop.
  void exportEntryAsync(const std::string& storageId, std::function<void(std::optional<std::string>)> done);
  void evictEntryPayload(std::size_t index);
  // TextClipboard implementation (used by UI controls for copy/paste). Reflects
  // the live selection, not history: a copy history declines to keep (password
  // hint, duplicate of a pin, blank or oversized text) is still what pastes.
  [[nodiscard]] std::optional<std::string> clipboardText() override;
  // Another number after each copy, also of the same text.
  [[nodiscard]] std::uint64_t copies() const noexcept { return m_copies; }
  void setClipboardText(std::string text) override;
  // Middle-click paste in shell text fields, through the toolkit's primary selection on `wayland`.
  void setPrimarySelectionSource(WaylandConnection* wayland);
  [[nodiscard]] std::optional<std::string> primaryText() override;
  void setPrimaryText(std::string text) override;
  void requestPrimaryText(std::function<void(std::optional<std::string>)> done) override;
  // The text another app has selected now, read through data control: it needs no keyboard focus. Nothing for no
  // text, a secret, or a read that fails. `done` may run at once, else on the main loop while the service lives.
  void readPrimarySelection(std::function<void(std::optional<std::string>)> done);

  // When disabled, the live clipboard transport stays active (so basic
  // copy/paste keeps working) but history is neither accumulated nor persisted.
  void setHistoryRetentionEnabled(bool enabled);
  void setMaxHistoryEntries(std::size_t maxEntries);

  // A Wayland selection is served by the client that owns it, so it disappears
  // when that client exits. When enabled, the shell claims the selection back
  // with the payload it already read, keeping the last copied item pasteable.
  // This is about the live selection, not the stored history, so it applies
  // regardless of history retention.
  void setKeepFromClosedApps(bool enabled);

  // Test seam: the byte budget is a constant in production, and reaching it for
  // real would mean pushing hundreds of megabytes through the transport.
  void setMaxHistoryBytesForTesting(std::size_t maxBytes);

  bool copyText(std::string text);
  // The local paths of a copied-files payload; a non-file URI stays as written.
  [[nodiscard]] static std::vector<std::filesystem::path> filePaths(std::span<const std::uint8_t> uriList);
  // A copied-files entry's textPreview: the file count, then the first paths (at least one).
  struct FilesPreview {
    std::size_t count = 0;
    std::vector<std::string_view> paths;
  };
  [[nodiscard]] static FilesPreview parseFilesPreview(std::string_view preview);
  bool copyText(std::string text, const std::string& mimeType);
  // Text that pastes but stays out of clipboard history, here and in other clipboard managers: the selection carries
  // the password-manager hint (x-kde-passwordManagerHint = "secret"). For one-time codes and the like.
  bool copySecretText(std::string text);
  bool copyImagePng(std::vector<std::uint8_t> png);
  // Takes the selection for a PNG that is still being encoded: a paste waits for fillImageOffer(). Nothing when the
  // selection cannot be set.
  [[nodiscard]] std::optional<std::uint64_t> offerImagePng();
  // Both do nothing once another copy has replaced the offer.
  void fillImageOffer(std::uint64_t offer, std::shared_ptr<const std::vector<std::uint8_t>> png);
  // Ends an offer that gets no picture: waiting pastes read nothing and the selection is dropped.
  void endImageOffer(std::uint64_t offer);
  bool copyEntry(const ClipboardEntry& entry);
  bool promoteEntry(std::size_t index);
  bool setEntryPinned(std::size_t index, bool pinned);
  bool removeHistoryEntry(std::size_t index);
  void clearUnpinnedHistory();
  void clearHistory();
  void setChangeCallback(ChangeCallback callback);
  void setPersistenceChangeCallback(ChangeCallback callback);
  void dispatchReadEvents(short revents);
  void dispatchPollEvents(const std::vector<pollfd>& fds, std::size_t startIdx, std::span<const PollTicket> tickets);

  // Protocol callback entrypoints used by the generated listeners.
  void handleDataOffer(void* offer);
  void handleOfferMimeType(void* offer, const char* mimeType);
  void handleSelection(void* offer);
  void handlePrimarySelection(void* offer);
  void handleDeviceFinished();
  void handleSourceSend(void* source, const char* mimeType, int fd);
  void handleSourceCancelled(void* source);

private:
  WaylandConnection* m_primaryWayland = nullptr;
  struct OfferState {
    void* offer = nullptr;
    std::vector<std::string> mimeTypes;
  };

  struct ActiveRead {
    int fd = -1;
    std::uint64_t generation = 0;
    void* offer = nullptr;
    std::string mimeType;
    std::vector<std::uint8_t> buffer;
    std::vector<std::string> offeredMimeTypes;
    // Set for selections advertising a password-manager hint: the text is kept
    // for paste only, never in history or the backup used for adoption.
    bool sensitive = false;
  };

  struct OutgoingSource {
    void* source = nullptr;
    std::vector<std::string> mimeTypes;
    // Null while an image offer waits for its picture.
    std::shared_ptr<const std::vector<std::uint8_t>> data;
    // The id of an image offer, else 0, and the pastes that wait for it.
    std::uint64_t imageOffer = 0;
    std::vector<int> waiting = {};
  };

  // The payload of the current selection, kept so it can be re-offered when its
  // owner exits. Deliberately not subject to the history entry cap: an item too
  // large to store is still one the user expects to be able to paste.
  struct SelectionBackup {
    std::vector<std::string> mimeTypes;
    std::string dataMimeType;
    std::shared_ptr<const std::vector<std::uint8_t>> data;
  };

  struct ActiveWrite {
    int fd = -1;
    std::uint64_t generation = 0;
    void* source = nullptr;
    std::shared_ptr<const std::vector<std::uint8_t>> data;
    std::size_t offset = 0;
  };

  [[nodiscard]] const OfferState* findOffer(void* offer) const;
  OfferState* findOffer(void* offer);
  void destroyOffer(void* offer);
  void clearOffers();
  void cancelActiveRead();
  void cancelActiveWrites();
  bool startReceive(void* offer);
  void finishRead(bool discard);
  void setSelectionText(std::optional<std::string> text);
  void adoptOrphanedSelection();
  void flushPendingOrphanAdopt();
  [[nodiscard]] static bool payloadLooksComplete(std::string_view mimeType, std::span<const std::uint8_t> data);
  void addToHistory(ClipboardEntry entry);
  // The order of a history: pinned entries first, then the others, newest first. Live changes and saved ones use these.
  [[nodiscard]] static std::size_t pinnedCount(const std::deque<ClipboardEntry>& entries) noexcept;
  static void insertNewest(std::deque<ClipboardEntry>& entries, ClipboardEntry entry);
  static void makeNewest(
      std::deque<ClipboardEntry>& entries, std::size_t index, std::chrono::system_clock::time_point capturedAt
  );
  static void changePin(std::deque<ClipboardEntry>& entries, std::size_t index, bool pinned);
  void activatePersistenceKey(security::SecureKey key);
  void setPersistenceState(ClipboardPersistenceState state, bool migrationPending);
  // What the open job found on disk. `state` is Ready or the failure to show.
  struct OpenResult {
    enum class Source { None, Encrypted, Legacy };
    ClipboardPersistenceState state = ClipboardPersistenceState::Ready;
    Source source = Source::None;
    std::deque<ClipboardEntry> entries;
    bool migrationPending = false;
    // Where the next change goes; empty when the index is due to be written again.
    std::optional<clipboard_journal::Position> journal;
  };
  // Sets Opening and reads the stored history on the storage worker; writes wait for the result.
  void openPersistence();
  void applyOpen(OpenResult result);
  void migrateLegacyHistory(std::deque<ClipboardEntry> entries);
  void removeLegacyAfterWrite();
  [[nodiscard]] static OpenResult readStorage(const security::SecureKey& key);
  [[nodiscard]] static bool readLegacyHistory(std::deque<ClipboardEntry>& entries);
  [[nodiscard]] static bool legacyStorageRemains();
  [[nodiscard]] static bool removeEncryptedStorage();
  // Deletes payload files whose id the manifest does not list.
  [[nodiscard]] static bool removeUnlistedPayloads(const std::unordered_set<std::string>& listed);
  struct EntryParser;
  [[nodiscard]] static bool parseManifest(
      std::span<const std::uint8_t> contents, bool legacy, EntryParser& parser, std::deque<ClipboardEntry>& entries,
      std::string& journalId
  );
  // An entry as the index and the journal hold it.
  struct SavedRow {
    std::string id;
    std::shared_ptr<const std::vector<std::string>> mimeTypes;
    std::string dataMimeType;
    std::string textPreview;
    std::size_t byteSize = 0;
    std::int64_t capturedAtMs = 0;
    bool pinned = false;
    std::uint64_t hash = 0;
  };
  // The changes a journal record can hold; every other writes the whole index, so deleted entries leave the disk.
  struct Added {
    SavedRow row;
    std::vector<std::string> dropped; // ids that made room for it
  };
  struct MadeNewest {
    std::string id;
    std::int64_t capturedAtMs = 0;
  };
  struct PinChanged {
    std::string id;
    bool pinned = false;
  };
  using HistoryChange = std::variant<Added, MadeNewest, PinChanged>;
  [[nodiscard]] static std::int64_t capturedAtMs(const ClipboardEntry& entry);
  [[nodiscard]] static SavedRow savedRow(const ClipboardEntry& entry);
  [[nodiscard]] static nlohmann::json rowJson(const SavedRow& row);
  [[nodiscard]] static nlohmann::json changeJson(const HistoryChange& change);
  // Makes a saved change to `entries`; false when it does not fit them.
  [[nodiscard]] static bool
  applyChange(std::span<const std::uint8_t> record, EntryParser& parser, std::deque<ClipboardEntry>& entries);
  void mergePersistedHistory(std::deque<ClipboardEntry> entries);
  // What a clear takes from the saved entries that were not in m_history when the user asked.
  enum class SavedClear : std::uint8_t { None, Unpinned, All };
  // Applies a clear that could not be written to the saved history: now when it can be opened, else once it is.
  void clearSavedHistory(SavedClear clear);
  // Drops what m_savedClear covers from `entries`, except entries still in m_history; true when any went.
  bool applySavedClear(std::deque<ClipboardEntry>& entries);
  [[nodiscard]] static bool removeLegacyStorage();
  // Every file operation runs here: one FIFO SharedWorker job, counted for the destructor drain.
  template <typename Result> void postStorageJob(std::function<Result()> work, std::function<void(Result)> done);
  [[nodiscard]] std::uint64_t writeGeneration() const;
  // False without a key, with retention off, and until the saved history has been read.
  [[nodiscard]] bool canPersist() const;
  // Writes the whole index when the journal, or a write that failed, holds more: an older shell reads the index alone.
  void foldJournal();
  // Queues a write of all of m_history; false when it cannot be saved.
  bool persistHistory();
  // Queues payloads, a manifest for `entries` and an empty journal; returns true once queued.
  bool persistEntries(std::deque<ClipboardEntry>& entries);
  // Queues the one change m_history just had, with the payload of `added`; without a journal, all of m_history.
  bool persistChange(HistoryChange change, ClipboardEntry* added = nullptr);
  struct PayloadWrite {
    std::string storageId;
    std::string path;
    ClipboardBytes data;
    bool synced = false;
  };
  // Moves the entry's payload to `payloads` unless it is on disk.
  void takePayload(ClipboardEntry& entry, std::vector<PayloadWrite>& payloads);
  // One storage job: writes the payloads, syncs those of `pins`, then runs `save`, which throws when it fails.
  void queueWrite(
      std::vector<PayloadWrite> payloads, std::vector<std::string> pins,
      std::shared_ptr<const clipboard_journal::Position> journal, std::function<void()> save
  );
  // Bounded wait for queued storage jobs; only the destructor calls it (SharedWorker drops queued jobs at exit).
  void drainPendingWrites();
  struct PersistResult {
    bool ok = false;
    std::string error;
    std::vector<std::string> payloadIds;
    std::vector<std::string> pinIds; // whose payloads are synced
    std::size_t payloadBytes = 0;
    std::int64_t elapsedMs = 0;
    std::uint64_t generation = 0;
    std::shared_ptr<const clipboard_journal::Position> journal;
    std::uint64_t journalBytes = 0;
  };
  // Cancels queued writes (key change, recovery, a failed write) without waiting: they skip their files, and their
  // payloads count as unwritten.
  void cancelPendingWrites();
  void finishPersist(const PersistResult& result);
  // Returns the ids it dropped.
  std::vector<std::string> trimHistoryToBudget();
  struct DecryptedPayload {
    ClipboardBytes bytes;
    std::uint64_t hash = 0;
  };
  [[nodiscard]] static std::optional<DecryptedPayload>
  decryptPayload(const security::SecureKey& key, const std::string& storageId, std::size_t byteSize,
                 std::string_view mimeType);
  [[nodiscard]] static std::uint64_t contentHash(std::span<const std::uint8_t> data);
  [[nodiscard]] ClipboardEntry* findEntry(std::string_view storageId);
  void handPayload(const ClipboardEntry& entry, const std::function<void(const ClipboardEntry*)>& done);
  void evictAllPayloads();
  [[nodiscard]] static bool loadLegacyEntryPayload(ClipboardEntry& entry);
  static void evictPayloadData(ClipboardEntry& entry);
  [[nodiscard]] static std::string stateDirectory();
  [[nodiscard]] static std::string manifestPath();
  [[nodiscard]] static std::string journalPath();
  [[nodiscard]] static std::string legacyManifestPath();
  [[nodiscard]] static std::string entriesDirectory();
  [[nodiscard]] static std::string payloadPathForId(std::string_view storageId);
  [[nodiscard]] static std::string legacyPayloadPathForId(std::string_view storageId);
  [[nodiscard]] static bool isValidStorageId(std::string_view storageId);
  [[nodiscard]] static std::string generateStorageId();
  [[nodiscard]] std::string chooseMimeType(const OfferState& offer) const;
  [[nodiscard]] static bool isTextMimeType(std::string_view mimeType);
  [[nodiscard]] static std::vector<std::string> mimeTypesForPayload(const std::string& dataMimeType);
  [[nodiscard]] static std::size_t maxEntryBytesFor(std::string_view mimeType);
  [[nodiscard]] static bool isEmptyTextPayload(std::span<const std::uint8_t> data);
  [[nodiscard]] static std::string buildTextPreview(std::span<const std::uint8_t> data);
  // Text: the start of the text. Copied files: the file count, then the paths one per line.
  [[nodiscard]] static std::string previewText(std::string_view mimeType, std::span<const std::uint8_t> data);
  bool copyData(std::vector<std::string> mimeTypes, std::vector<std::uint8_t> data);
  bool copyData(std::vector<std::string> mimeTypes, std::shared_ptr<const std::vector<std::uint8_t>> data);
  // A new data source that offers `mimeTypes`, listed in m_outgoingSources and set as the selection; null on failure.
  OutgoingSource* setSource(std::vector<std::string> mimeTypes);
  static void closeWaiting(OutgoingSource& outgoing);
  bool queueOutgoingWrite(void* source, int fd, std::shared_ptr<const std::vector<std::uint8_t>> data);
  void dispatchWriteEvents(int fd, std::uint64_t generation, short revents);
  void drainOutgoingWrite(std::size_t index);
  void closeActiveWrite(std::size_t index);
  void notifyChanged() const;

  void* m_manager = nullptr;
  const DataControlOps* m_ops = nullptr;
  wl_seat* m_seat = nullptr;
  void* m_device = nullptr;

  std::vector<OfferState> m_offers;
  void* m_selectionOffer = nullptr;
  void* m_primaryOffer = nullptr;
  std::uint64_t m_nextPollGeneration = 1;
  std::uint64_t m_lastImageOffer = 0;
  ActiveRead m_activeRead;
  std::vector<OutgoingSource> m_outgoingSources;
  std::vector<ActiveWrite> m_activeWrites;

  std::deque<ClipboardEntry> m_history;
  std::size_t m_historyBytes = 0;
  std::uint64_t m_changeVersion = 0;
  std::uint64_t m_copies = 0;
  bool m_historyRetention = true;
  bool m_keepFromClosedApps = true;
  bool m_pendingOrphanAdopt = false;
  std::size_t m_maxHistoryBytes;
  std::optional<SelectionBackup> m_selectionBackup;
  // Text of the live selection, or nullopt when it is empty or not text.
  std::optional<std::string> m_selectionText;
  std::size_t m_maxHistoryEntries = static_cast<std::size_t>(andromeda::config::kClipboardHistoryDefaultEntries);
  security::StorageKeyProvider& m_storageKeyProvider;
  std::shared_ptr<const security::SecureKey> m_dataKey;
  struct PendingWrites {
    std::mutex mutex;
    std::condition_variable finished;
    int count = 0;
    // Jobs from an older generation write nothing.
    std::uint64_t generation = 0;
    // Set by a failed job; later jobs write nothing (their manifest would list the missing payload) until the main
    // thread has seen the failure.
    bool failed = false;
  };
  std::shared_ptr<PendingWrites> m_pendingWrites = std::make_shared<PendingWrites>();
  // Set while the index and its journal, with the writes queued for them, hold exactly m_history.
  struct Journal {
    std::shared_ptr<clipboard_journal::Position> at; // the storage jobs move it
    std::uint32_t records = 0;                       // queued ones included
    std::uint64_t bytes = 0;                         // after the last write that reported back
  };
  std::optional<Journal> m_journal;
  // Payloads freed from memory once their write lands (the entry just captured).
  std::unordered_set<std::string> m_evictAfterWrite;
  // Payloads queued but not yet confirmed written.
  std::unordered_set<std::string> m_queuedPayloads;
  // Pins whose payload may not be on the disk yet, and whether the saved history can name a pin.
  std::unordered_set<std::string> m_unsyncedPins;
  bool m_savedPins = false;
  // The saved history has been read, or is to be replaced: before that a write would lose it.
  bool m_storeRead = false;
  // Storage jobs whose completion has not run on the main thread.
  int m_storageJobs = 0;
  // Counts openPersistence calls; a completed open applies only when it is the newest.
  LatestRequest m_openRequest;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  // Shared by every PayloadHold; expired while none lives.
  std::weak_ptr<void> m_payloadHold;
  ClipboardPersistenceState m_persistenceState = ClipboardPersistenceState::Opening;
  SavedClear m_savedClear = SavedClear::None;
  bool m_persistenceMigrationPending = false;
  ChangeCallback m_changeCallback;
  ChangeCallback m_persistenceChangeCallback;
};
