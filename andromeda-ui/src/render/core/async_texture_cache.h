#pragma once

#include "core/signal.h"
#include "core/sys/sys.h"
#include "core/poll_source.h"
#include "core/idle_worker_slots.h"
#include "render/core/texture_handle.h"
#include "util/bounded_cache.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class GlSharedContext;
class TextureManager;

// Decode steps beyond scaling; part of the cache key, so one file can be resident with different options.
struct TextureDecodeOptions {
  bool centerSquareCrop = false;
  // For a large file shown small: reads a copy kept on disk, 512, 1024 or 2048 px on its long edge. Every request that
  // one of these serves shares its texture, so a page that shows the file in several sizes decodes it once.
  bool smallCopy = false;
  int blurRadius = 0;
  std::uint64_t sourceStamp = 0; // file size and mtime: a rewritten file is a new key; 0 = not stamped
  [[nodiscard]] bool operator==(const TextureDecodeOptions&) const = default;
};

class AsyncTextureCache : public PollSource {
public:
  using TextureReadyCallback = std::function<void(TextureHandle)>;
  using DecodeOptions = TextureDecodeOptions;

  class ReadySubscription {
  public:
    ReadySubscription() = default;
    ~ReadySubscription();

    ReadySubscription(const ReadySubscription&) = delete;
    ReadySubscription& operator=(const ReadySubscription&) = delete;

    ReadySubscription(ReadySubscription&& other) noexcept;
    ReadySubscription& operator=(ReadySubscription&& other) noexcept;

    void disconnect();

  private:
    friend class AsyncTextureCache;

    ReadySubscription(AsyncTextureCache* cache, std::weak_ptr<void> lifetimeToken, std::uint64_t id);

    AsyncTextureCache* m_cache = nullptr;
    std::weak_ptr<void> m_lifetimeToken;
    std::uint64_t m_id = 0;
  };

  AsyncTextureCache();
  ~AsyncTextureCache() override;

  AsyncTextureCache(const AsyncTextureCache&) = delete;
  AsyncTextureCache& operator=(const AsyncTextureCache&) = delete;

  void initialize(GlSharedContext* sharedGl);
  void setMakeCurrentCallback(std::function<void()> callback) { m_makeCurrentCallback = std::move(callback); }
  [[nodiscard]] ReadySubscription
  subscribeReady(
      const std::string& path, int targetSize, bool mipmap, TextureReadyCallback callback, DecodeOptions options = {}
  );

  [[nodiscard]] TextureHandle acquire(const std::string& path, int targetSize = 0, bool mipmap = false, DecodeOptions options = {});
  [[nodiscard]] TextureHandle peek(const std::string& path, int targetSize = 0, bool mipmap = false, DecodeOptions options = {}) const;
  // True once a decode of this request failed; ready subscribers then get an empty handle.
  [[nodiscard]] bool failed(const std::string& path, int targetSize = 0, bool mipmap = false, DecodeOptions options = {}) const;
  void release(const std::string& path, int targetSize = 0, bool mipmap = false, DecodeOptions options = {});
  void trimUnused(std::size_t maxUnusedEntries = 0);
  void evictUnusedBefore(std::chrono::steady_clock::time_point cutoff);
  // Frees every unused entry each time `release` emits (RenderContext::unusedCacheRelease).
  void releaseUnusedOn(Signal<>& release) {
    m_releaseConn = release.connect([this] { trimUnused(0); });
  }
  // Frees unused entries untouched before `cutoff` each time `expiry` emits (RenderContext::idleCacheExpiry).
  void releaseIdleOn(Signal<std::chrono::steady_clock::time_point>& expiry) {
    m_idleConn = expiry.connect([this](std::chrono::steady_clock::time_point cutoff) { evictUnusedBefore(cutoff); });
  }
  void abandonGpuResources() noexcept;
  void reloadResidentTextures();
  // Reads every file that failed again: files changed on disk. Subscribers of an entry in use hear the outcome.
  void retryFailed();

  [[nodiscard]] int pollTimeoutMs() const override { return -1; }
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  struct RequestKey {
    std::string path;
    int targetSize = 0;
    bool mipmap = false;
    DecodeOptions options;

    [[nodiscard]] bool operator==(const RequestKey& other) const noexcept {
      return path == other.path && targetSize == other.targetSize && mipmap == other.mipmap && options == other.options;
    }
  };

  struct RequestKeyHash {
    [[nodiscard]] std::size_t operator()(const RequestKey& key) const noexcept;
  };

  struct Entry {
    TextureHandle handle;
    int refCount = 0;
    bool failed = false;
  };

  struct DecodedJob {
    RequestKey key;
    std::vector<std::uint8_t> rgba;
    int width = 0;
    int height = 0;
    int sourceWidth = 0;
    int sourceHeight = 0;
    bool failed = false;
  };

  struct ReadyListener {
    RequestKey key;
    TextureReadyCallback callback;
  };

  void workerLoop(std::size_t slot);
  void signalMain();
  void pushResult(DecodedJob job);
  void makeCurrent();
  void requestDecode(const RequestKey& key);
  void removeReadyListener(std::uint64_t id);
  void notifyReady(const RequestKey& key, TextureHandle handle);

  [[nodiscard]] static RequestKey makeKey(const std::string& path, int targetSize, bool mipmap, DecodeOptions options);

  GlSharedContext* m_sharedGl = nullptr;
  std::function<void()> m_makeCurrentCallback;
  std::unique_ptr<TextureManager> m_textureManager;
  sys::WakeFd m_wake;
  std::unique_ptr<IdleWorkerSlots> m_workers; // guarded by m_queueMutex
  std::atomic<bool> m_shutdown{false};

  mutable std::mutex m_queueMutex;
  std::condition_variable m_queueCv;
  std::deque<RequestKey> m_jobQueue;
  std::unordered_set<RequestKey, RequestKeyHash> m_inFlight;
  std::unordered_set<RequestKey, RequestKeyHash> m_canceled;

  mutable std::mutex m_resultMutex;
  std::deque<DecodedJob> m_results;

  // Main thread only state.
  std::unordered_map<RequestKey, Entry, RequestKeyHash> m_entries;
  // Zero-ref entries that keep their texture (or failure) resident, value: texture bytes. Evicting unloads the
  // texture and erases the entry from m_entries.
  BoundedCache<RequestKey, std::size_t, RequestKeyHash> m_unused;
  // Reads under way at retryFailed(): one that fails may have read the old file, so it is read once more.
  std::unordered_set<RequestKey, RequestKeyHash> m_readAgain;
  std::unordered_map<std::uint64_t, ReadyListener> m_readyListeners;
  std::uint64_t m_nextReadyListenerId = 0;
  std::shared_ptr<int> m_lifetimeToken = std::make_shared<int>(0);
  Signal<>::ScopedConnection m_releaseConn; // last: disconnects before the entries go
  Signal<std::chrono::steady_clock::time_point>::ScopedConnection m_idleConn;
};
