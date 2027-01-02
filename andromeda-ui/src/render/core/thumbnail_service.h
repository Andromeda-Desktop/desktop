#pragma once

#include "core/sys/sys.h"
#include "core/poll_source.h"
#include "core/idle_worker_slots.h"
#include "core/signal.h"
#include "render/core/texture_handle.h"
#include "render/core/thumbnail_pipeline.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class TextureManager;

// Shared async thumbnail loader. Worker threads run thumbnail_pipeline (cache
// first, then a decode); the main loop uploads finished pixmaps through
// TextureManager via uploadPending(). A file that only Thumbnailer1 can read
// waits for it on a thread of its own, never on a decode worker. The service
// keeps explicit in-memory acquire/release ownership.
class ThumbnailService : public PollSource {
public:
  using PendingUploadCallback = std::function<void()>;
  using ReadyCallback = std::function<void(const std::string& path, TextureHandle handle)>;

  // Default thumbnail long-edge in pixels. Callers wanting a sharper preview in
  // a larger box pass an explicit targetPx; each distinct size is cached
  // separately (in memory and on disk).
  static constexpr int kDefaultTargetPx = 192;

  class Subscription {
  public:
    Subscription() = default;
    ~Subscription();

    Subscription(const Subscription&) = delete;
    Subscription& operator=(const Subscription&) = delete;

    Subscription(Subscription&& other) noexcept;
    Subscription& operator=(Subscription&& other) noexcept;

    void disconnect();

  private:
    friend class ThumbnailService;

    explicit Subscription(std::function<void()> disconnect);

    std::function<void()> m_disconnect;
  };

  // The blocking work of one request; the default is thumbnail_pipeline (cache, then a decode in this process).
  using Resolver = std::function<std::optional<thumbnail_pipeline::Pixels>(const std::string& path, int targetPx)>;

  ThumbnailService();
  // workers 0 = by core count. outside: the work of a request that `resolver` had no pixels for and that waits for
  // another process (the default asks Thumbnailer1); it runs one request at a time, beside the workers.
  ThumbnailService(Resolver resolver, std::size_t workers, Resolver outside = {});
  ~ThumbnailService() override;

  ThumbnailService(const ThumbnailService&) = delete;
  ThumbnailService& operator=(const ThumbnailService&) = delete;

  // Decode completion is only a wakeup: consumers should schedule an update,
  // call uploadPending() with their current render context, then re-query
  // visible thumbnail handles.
  [[nodiscard]] Subscription subscribePendingUpload(PendingUploadCallback callback);
  [[nodiscard]] Subscription
  subscribeReady(const std::string& path, ReadyCallback callback, int targetPx = kDefaultTargetPx);

  // Visible requests run before Prefetch ones (rows just outside the view).
  // Now jumps ahead of every queued request (the Gallery photo the user is looking at).
  enum class Priority { Now, Visible, Prefetch };

  // Returns the uploaded handle if already decoded, or {0} if a decode is
  // pending. Each acquire must be paired with a release() using the same
  // (path, targetPx).
  [[nodiscard]] TextureHandle
  acquire(const std::string& path, int targetPx = kDefaultTargetPx, Priority priority = Priority::Visible);

  // Moves a queued Prefetch request ahead of other Prefetch requests, behind the queued Visible ones.
  void prioritize(const std::string& path, int targetPx = kDefaultTargetPx);

  // Non-owning lookup used while refreshing an already-acquired thumbnail.
  [[nodiscard]] TextureHandle peek(const std::string& path, int targetPx = kDefaultTargetPx) const;

  // An acquired thumbnail that is still on its way: neither uploaded nor failed.
  [[nodiscard]] bool pending(const std::string& path, int targetPx = kDefaultTargetPx) const;

  // The file at `path` changed: decodes every held size again. The old texture stays until the new one uploads.
  void reload(const std::string& path);

  // Releases one acquire() owner. A request that has not started yet leaves the queue when the last owner
  // releases it; the texture and a running decode stay until the next dispatch, for an acquire in the same turn.
  // After keepReleasedUntil the texture stays longer.
  void release(const std::string& path, int targetPx = kDefaultTargetPx);

  // What scrolls out of sight and back needs no second decode: released textures stay, the newest up to
  // kKeptReleasedBytes, until `expiry` emits a cutoff after their release (RenderContext::idleCacheExpiry).
  void keepReleasedUntil(Signal<std::chrono::steady_clock::time_point>& expiry);
  static constexpr std::size_t kKeptReleasedBytes = 32UZ * 1024 * 1024;

  // Uploads decoded pixmaps to textures. Must run on the main thread with the
  // owning render context current.
  [[nodiscard]] bool uploadPending(TextureManager& textures);
  // Rises with each uploadPending() that changed an entry. A service shared by windows: one window's layout uploads
  // for all of them, so each compares this with the value it last drew.
  [[nodiscard]] std::uint64_t uploadRevision() const noexcept { return m_uploadRevision; }
  void abandonGpuResources() noexcept;
  void invalidateGpuResources(TextureManager& textures);

  [[nodiscard]] int pollTimeoutMs() const override { return -1; }
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  // Identifies a cached thumbnail: same source decoded at different long-edge
  // sizes are independent entries.
  struct RequestKey {
    std::string path;
    int targetPx = kDefaultTargetPx;

    bool operator==(const RequestKey& other) const = default;
  };

  struct RequestKeyHash {
    std::size_t operator()(const RequestKey& key) const noexcept;
  };

  struct DecodedJob {
    RequestKey key;
    std::vector<std::uint8_t> rgba;
    int width = 0;
    int height = 0;
    bool failed = false;
  };

  // Where a request waits and runs; a queue is guarded by m_queueMutex.
  struct Lane {
    struct Queued {
      RequestKey key;
      Priority priority = Priority::Visible;
    };
    std::deque<Queued> visible; // Now ones at its front
    std::deque<Queued> prefetch;
    std::unordered_set<RequestKey, RequestKeyHash> visibleQueued; // keys with a copy in `visible`
    std::condition_variable cv;
    std::unique_ptr<IdleWorkerSlots> workers;
  };

  void workerLoop(Lane& lane, std::size_t slot);
  // With m_queueMutex held:
  [[nodiscard]] Lane& laneOf(const RequestKey& key) { return m_outsideKeys.contains(key) ? m_outside : m_decodes; }
  void queueIn(Lane& lane, const RequestKey& key, Priority priority);
  void forget(const RequestKey& key);
  void signalMain();
  void pushResult(DecodedJob job);
  void deleteAllTextures();
  void notifyPendingUpload();
  void notifyReady(const RequestKey& key, TextureHandle handle);
  void enqueueDecodeIfNeeded(const RequestKey& key, Priority priority = Priority::Visible);
  void dropUnowned();
  void dropEntry(const RequestKey& key);

  struct CacheEntry {
    TextureHandle handle;
    std::size_t refCount = 0;
    std::chrono::steady_clock::time_point releasedAt; // by its last owner
    bool failed = false;
  };

  struct PendingListener {
    PendingUploadCallback callback;
  };

  struct ReadyListener {
    RequestKey key;
    ReadyCallback callback;
  };

  const Resolver m_resolver;
  const Resolver m_outsideResolver;
  sys::WakeFd m_wake;
  std::atomic<bool> m_shutdown{false};

  mutable std::mutex m_queueMutex;
  Lane m_decodes;
  Lane m_outside; // one thread: Thumbnailer1 runs one job at a time, so more would only wait
  // Queued and running requests; m_canceled holds running ones released before their result arrived.
  std::unordered_set<RequestKey, RequestKeyHash> m_inFlight;
  std::unordered_set<RequestKey, RequestKeyHash> m_canceled;
  std::unordered_set<RequestKey, RequestKeyHash> m_running; // popped by a worker, result not yet taken
  std::unordered_set<RequestKey, RequestKeyHash> m_rerun; // running ones whose file changed: decode again
  std::unordered_set<RequestKey, RequestKeyHash> m_outsideKeys; // those of m_inFlight that are in m_outside

  mutable std::mutex m_resultMutex;
  std::deque<DecodedJob> m_results;

  // Main thread only state.
  TextureManager* m_textureManager = nullptr;
  std::uint64_t m_uploadRevision = 0;
  bool m_announced = false; // the listeners know about the results waiting for upload
  bool m_unannounced = false; // a layout uploaded results before their wakeup: the listeners are still to be told
  std::unordered_map<RequestKey, CacheEntry, RequestKeyHash> m_entries;
  std::unordered_set<RequestKey, RequestKeyHash> m_unowned; // entries at refCount 0: dropped or kept at the next dispatch
  bool m_keepReleased = false;
  Signal<std::chrono::steady_clock::time_point>::ScopedConnection m_expiryConn;
  std::unordered_map<std::uint64_t, PendingListener> m_pendingListeners;
  std::unordered_map<std::uint64_t, ReadyListener> m_readyListeners;
  std::uint64_t m_nextListenerId = 1;
  std::shared_ptr<bool> m_lifetimeToken = std::make_shared<bool>(true);
};
