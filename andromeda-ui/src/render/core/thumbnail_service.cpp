#include "render/core/thumbnail_service.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "render/core/texture_manager.h"
#include "render/core/thumbnail_pipeline.h"

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("thumbnail");
  constexpr std::size_t kMinWorkers = 2;
  constexpr std::size_t kMaxWorkers = 4;

} // namespace

std::size_t ThumbnailService::RequestKeyHash::operator()(const RequestKey& key) const noexcept {
  const std::size_t pathHash = std::hash<std::string>{}(key.path);
  const std::size_t sizeHash = std::hash<int>{}(key.targetPx);
  return pathHash ^ (sizeHash + 0x9e3779b97f4a7c15ULL + (pathHash << 6U) + (pathHash >> 2U));
}

ThumbnailService::Subscription::Subscription(std::function<void()> disconnect) : m_disconnect(std::move(disconnect)) {}

ThumbnailService::Subscription::~Subscription() { disconnect(); }

ThumbnailService::Subscription::Subscription(Subscription&& other) noexcept
    : m_disconnect(std::move(other.m_disconnect)) {}

ThumbnailService::Subscription& ThumbnailService::Subscription::operator=(Subscription&& other) noexcept {
  if (this == &other) {
    return *this;
  }
  disconnect();
  m_disconnect = std::move(other.m_disconnect);
  return *this;
}

void ThumbnailService::Subscription::disconnect() {
  if (!m_disconnect) {
    return;
  }
  auto disconnect = std::move(m_disconnect);
  m_disconnect = nullptr;
  disconnect();
}

ThumbnailService::ThumbnailService()
    : ThumbnailService(
          [](const std::string& path, int targetPx) {
            return thumbnail_pipeline::resolve(path, targetPx, thumbnail_pipeline::generateHere);
          },
          0,
          [](const std::string& path, int targetPx) {
            return thumbnail_pipeline::resolve(path, targetPx, thumbnail_pipeline::generate);
          }
      ) {}

ThumbnailService::ThumbnailService(Resolver resolver, std::size_t workers, Resolver outside)
    : m_resolver(std::move(resolver)), m_outsideResolver(std::move(outside)) {
  static std::once_flag pruned;
  std::call_once(pruned, [] { BlockingPool::instance().run([] { thumbnail_pipeline::pruneCache(); }); });
  if (!m_wake.valid()) {
    kLog.warn("failed to create the wake fd; thumbnail wakeups will be disabled");
  }

  const unsigned hc = std::thread::hardware_concurrency();
  const std::size_t suggested = (hc == 0) ? kMinWorkers : std::max<std::size_t>(kMinWorkers, hc / 2);
  const std::size_t n = workers > 0 ? workers : std::clamp<std::size_t>(suggested, kMinWorkers, kMaxWorkers);
  m_decodes.workers = std::make_unique<IdleWorkerSlots>(n, "dsk-thumb");
  m_outside.workers = std::make_unique<IdleWorkerSlots>(1, "dsk-thumb-ask");
}

ThumbnailService::~ThumbnailService() {
  if (m_lifetimeToken != nullptr) {
    *m_lifetimeToken = false;
  }
  m_pendingListeners.clear();
  m_readyListeners.clear();

  {
    std::scoped_lock lock(m_queueMutex);
    m_shutdown.store(true);
  }
  for (Lane* lane : {&m_decodes, &m_outside}) {
    lane->cv.notify_all();
  }
  m_decodes.workers->joinAll(); // first: a decode worker starts the outside one
  m_outside.workers->joinAll();

  deleteAllTextures();

}

ThumbnailService::Subscription ThumbnailService::subscribePendingUpload(PendingUploadCallback callback) {
  if (!callback) {
    return {};
  }

  const std::uint64_t id = m_nextListenerId++;
  m_pendingListeners.emplace(id, PendingListener{.callback = std::move(callback)});
  bool hasPendingResults = false;
  {
    std::scoped_lock lock(m_resultMutex);
    hasPendingResults = !m_results.empty();
  }
  if (hasPendingResults && m_pendingListeners.contains(id) && m_pendingListeners[id].callback) {
    m_pendingListeners[id].callback();
  }

  std::weak_ptr<bool> token = m_lifetimeToken;
  return Subscription([this, token, id] {
    auto alive = token.lock();
    if (alive == nullptr || !*alive) {
      return;
    }
    m_pendingListeners.erase(id);
  });
}

ThumbnailService::Subscription
ThumbnailService::subscribeReady(const std::string& path, ReadyCallback callback, int targetPx) {
  if (path.empty() || !callback) {
    return {};
  }

  const TextureHandle current = peek(path, targetPx);
  if (current.id != 0) {
    callback(path, current);
    return {};
  }

  const std::uint64_t id = m_nextListenerId++;
  m_readyListeners.emplace(
      id, ReadyListener{.key = RequestKey{.path = path, .targetPx = targetPx}, .callback = std::move(callback)}
  );

  std::weak_ptr<bool> token = m_lifetimeToken;
  return Subscription([this, token, id] {
    auto alive = token.lock();
    if (alive == nullptr || !*alive) {
      return;
    }
    m_readyListeners.erase(id);
  });
}

TextureHandle ThumbnailService::acquire(const std::string& path, int targetPx, Priority priority) {
  if (path.empty()) {
    return {};
  }

  const RequestKey key{.path = path, .targetPx = targetPx};
  CacheEntry& entry = m_entries[key];
  ++entry.refCount;
  if (entry.handle.id != 0 || entry.failed) {
    return entry.handle;
  }

  enqueueDecodeIfNeeded(key, priority);
  return {};
}

void ThumbnailService::prioritize(const std::string& path, int targetPx) {
  const RequestKey key{.path = path, .targetPx = targetPx};
  std::scoped_lock lock(m_queueMutex);
  // A second copy at the front; the worker runs whichever it meets first and skips the other (m_running).
  if (m_inFlight.contains(key) && !m_running.contains(key)) {
    laneOf(key).prefetch.push_front({.key = key, .priority = Priority::Prefetch});
  }
}

TextureHandle ThumbnailService::peek(const std::string& path, int targetPx) const {
  const auto it = m_entries.find(RequestKey{.path = path, .targetPx = targetPx});
  if (it == m_entries.end()) {
    return {};
  }
  return it->second.handle;
}

bool ThumbnailService::pending(const std::string& path, int targetPx) const {
  const auto it = m_entries.find(RequestKey{.path = path, .targetPx = targetPx});
  return it != m_entries.end() && it->second.handle.id == 0 && !it->second.failed;
}

void ThumbnailService::reload(const std::string& path) {
  for (auto& [key, entry] : m_entries) {
    if (key.path == path && entry.refCount == 0 && entry.handle.id != 0 && m_textureManager != nullptr) {
      m_textureManager->unload(entry.handle); // kept: the next acquire reads the changed file
      entry.handle = {};
    }
    if (key.path == path && entry.refCount > 0) {
      entry.failed = false;
      {
        // A running decode may have read the old bytes: its result shows, then this decode replaces it.
        std::scoped_lock lock(m_queueMutex);
        if (m_running.contains(key)) {
          m_rerun.insert(key);
          continue;
        }
      }
      enqueueDecodeIfNeeded(key);
    }
  }
}

void ThumbnailService::release(const std::string& path, int targetPx) {
  const RequestKey key{.path = path, .targetPx = targetPx};
  const auto it = m_entries.find(key);
  if (it == m_entries.end()) {
    return;
  }

  CacheEntry& entry = it->second;
  if (entry.refCount > 0) {
    --entry.refCount;
  }

  if (entry.refCount > 0) {
    return;
  }

  {
    // Queued: its queue copy goes stale and the worker skips it.
    std::scoped_lock lock(m_queueMutex);
    if (!m_running.contains(key)) {
      forget(key);
    }
  }
  // A rebuild releases and acquires again in one loop turn: the texture and a running decode wait for dispatch.
  entry.releasedAt = std::chrono::steady_clock::now();
  m_unowned.insert(key);
  if (m_wake.valid()) {
    signalMain();
  } else {
    dropUnowned(); // no dispatch would come
  }
}

void ThumbnailService::dropEntry(const RequestKey& key) {
  const auto it = m_entries.find(key);
  if (it->second.handle.id != 0 && m_textureManager != nullptr) {
    m_textureManager->unload(it->second.handle);
  }
  m_entries.erase(it);
  std::scoped_lock lock(m_queueMutex);
  // Running: its result is dropped.
  if (m_running.contains(key)) {
    m_canceled.insert(key);
  } else {
    forget(key);
  }
}

void ThumbnailService::dropUnowned() {
  struct Kept {
    RequestKey key;
    std::chrono::steady_clock::time_point releasedAt;
    std::size_t bytes = 0;
  };
  std::vector<Kept> kept;
  std::size_t bytes = 0;
  for (const RequestKey& key : std::exchange(m_unowned, {})) {
    const auto it = m_entries.find(key);
    if (it == m_entries.end() || it->second.refCount > 0) {
      continue;
    }
    const TextureHandle& handle = it->second.handle;
    if (m_keepReleased && handle.id != 0) {
      const std::size_t size = static_cast<std::size_t>(handle.width) * static_cast<std::size_t>(handle.height) * 4;
      kept.push_back({.key = key, .releasedAt = it->second.releasedAt, .bytes = size});
      bytes += size;
    } else {
      dropEntry(key);
    }
  }
  if (bytes > kKeptReleasedBytes) {
    std::ranges::sort(kept, {}, &Kept::releasedAt);
  }
  for (Kept& one : kept) {
    if (bytes > kKeptReleasedBytes) {
      bytes -= one.bytes;
      dropEntry(one.key);
    } else {
      m_unowned.insert(std::move(one.key));
    }
  }
}

void ThumbnailService::keepReleasedUntil(Signal<std::chrono::steady_clock::time_point>& expiry) {
  m_keepReleased = true;
  m_expiryConn = expiry.connect([this](std::chrono::steady_clock::time_point cutoff) {
    std::erase_if(m_unowned, [this, cutoff](const RequestKey& key) {
      const auto it = m_entries.find(key);
      if (it == m_entries.end() || it->second.refCount > 0) {
        return true;
      }
      if (it->second.releasedAt >= cutoff) {
        return false;
      }
      dropEntry(key);
      return true;
    });
  });
}

void ThumbnailService::enqueueDecodeIfNeeded(const RequestKey& key, Priority priority) {
  std::scoped_lock lock(m_queueMutex);
  m_canceled.erase(key);
  Lane& lane = laneOf(key);
  if (m_inFlight.contains(key)) {
    if (m_running.contains(key) || priority == Priority::Prefetch
        || (priority == Priority::Visible && lane.visibleQueued.contains(key))) {
      return;
    }
    // A second copy, at the front for Now; the worker skips the stale one.
  }
  m_inFlight.insert(key);
  queueIn(lane, key, priority);
}

void ThumbnailService::queueIn(Lane& lane, const RequestKey& key, Priority priority) {
  if (priority == Priority::Prefetch) {
    lane.prefetch.push_back({.key = key, .priority = priority});
  } else {
    lane.visibleQueued.insert(key);
    if (priority == Priority::Now) {
      lane.visible.push_front({.key = key, .priority = priority});
    } else {
      lane.visible.push_back({.key = key, .priority = priority});
    }
  }
  lane.workers->spawn([this, &lane](std::size_t slot) { workerLoop(lane, slot); });
  lane.cv.notify_one();
}

void ThumbnailService::forget(const RequestKey& key) {
  m_inFlight.erase(key);
  m_outsideKeys.erase(key);
}

bool ThumbnailService::uploadPending(TextureManager& textures) {
  m_textureManager = &textures;

  std::deque<DecodedJob> jobs;
  {
    std::scoped_lock lock(m_resultMutex);
    jobs = std::move(m_results);
    m_results.clear();
  }
  if (jobs.empty()) {
    return false;
  }

  const auto start = std::chrono::steady_clock::now();
  std::size_t uploaded = 0;
  bool changed = false;
  // Uploads past this time wait for the next frame, so a burst of decodes during a scroll never costs one frame more
  // than the budget.
  constexpr auto kFrameBudget = std::chrono::microseconds(3000);
  for (auto it = jobs.begin(); it != jobs.end(); ++it) {
    if (uploaded > 0 && std::chrono::steady_clock::now() - start >= kFrameBudget) {
      {
        std::scoped_lock lock(m_resultMutex);
        m_results.insert(m_results.begin(), std::make_move_iterator(it), std::make_move_iterator(jobs.end()));
      }
      signalMain();
      break;
    }
    auto& job = *it;
    bool dropped = false;
    bool rerun = false;
    {
      std::scoped_lock lock(m_queueMutex);
      forget(job.key);
      m_running.erase(job.key);
      rerun = m_rerun.erase(job.key) > 0;
      if (auto c = m_canceled.find(job.key); c != m_canceled.end()) {
        m_canceled.erase(c);
        dropped = true;
      }
    }
    if (dropped) {
      continue;
    }

    auto entryIt = m_entries.find(job.key);
    if (entryIt == m_entries.end()) {
      continue;
    }
    if (rerun) {
      enqueueDecodeIfNeeded(job.key);
    }
    if (job.failed || job.rgba.empty() || job.width <= 0 || job.height <= 0) {
      entryIt->second.failed = true;
      changed = true;
      continue;
    }

    TextureHandle handle = textures.loadFromRgba(job.rgba.data(), job.width, job.height);
    if (handle.id == 0) {
      kLog.warn("failed to upload thumbnail texture for {}", job.key.path);
      entryIt->second.failed = true;
      changed = true;
      continue;
    }

    if (entryIt->second.handle.id != 0 && m_textureManager != nullptr) {
      m_textureManager->unload(entryIt->second.handle);
    }
    entryIt->second.handle = handle;
    entryIt->second.failed = false;
    changed = true;
    ++uploaded;
    notifyReady(job.key, handle);
  }
  if (uploaded > 0) {
    kLog.debug("thumbnails uploaded {} in {:.2f} ms", uploaded,
               std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
  }
  if (changed) {
    ++m_uploadRevision;
    m_unannounced = m_unannounced || !m_announced;
  }
  m_announced = false;
  return changed;
}

void ThumbnailService::invalidateGpuResources(TextureManager& textures) {
  m_textureManager = &textures;

  std::vector<RequestKey> liveKeys;
  liveKeys.reserve(m_entries.size());
  for (auto& [key, entry] : m_entries) {
    if (entry.handle.id != 0) {
      m_textureManager->unload(entry.handle);
    }
    entry.handle = {};
    entry.failed = false;
    if (entry.refCount > 0) {
      liveKeys.push_back(key);
    }
  }

  for (const RequestKey& key : liveKeys) {
    enqueueDecodeIfNeeded(key);
  }
}

void ThumbnailService::abandonGpuResources() noexcept {
  for (auto& [key, entry] : m_entries) {
    (void)key;
    entry.handle = {};
    entry.failed = false;
  }
  m_textureManager = nullptr;
}

void ThumbnailService::doAddPollFds(std::vector<pollfd>& fds) {
  if (!m_wake.valid()) {
    return;
  }
  fds.push_back({.fd = m_wake.pollFd(), .events = POLLIN, .revents = 0});
}

void ThumbnailService::dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) {
  if (!m_wake.valid() || startIdx >= fds.size()) {
    return;
  }
  if ((fds[startIdx].revents & POLLIN) == 0) {
    return;
  }

  m_wake.drain();
  dropUnowned();

  bool hasResults = false;
  std::vector<RequestKey> dropped;
  {
    std::scoped_lock lock(m_resultMutex);
    std::erase_if(m_results, [this, &dropped](const DecodedJob& job) {
      if (m_entries.contains(job.key)) {
        return false;
      }
      dropped.push_back(job.key);
      return true;
    });
    hasResults = !m_results.empty();
  }
  if (!dropped.empty()) {
    // uploadPending() does this for the results it takes. Left as running, the picture would never be decoded again.
    std::scoped_lock lock(m_queueMutex);
    for (const RequestKey& key : dropped) {
      forget(key);
      m_running.erase(key);
      m_rerun.erase(key);
      m_canceled.erase(key);
    }
  }
  if (hasResults || m_unannounced) {
    m_announced = hasResults;
    m_unannounced = false;
    notifyPendingUpload();
  }
}

void ThumbnailService::signalMain() {
  if (!m_wake.valid()) {
    return;
  }
  if (!m_wake.signal()) {
    kLog.warn("failed to signal thumbnail wake: errno={}", errno);
  }
}

void ThumbnailService::pushResult(DecodedJob job) {
  {
    std::scoped_lock lock(m_resultMutex);
    m_results.push_back(std::move(job));
  }
  signalMain();
}

void ThumbnailService::deleteAllTextures() {
  for (auto& [key, entry] : m_entries) {
    (void)key;
    if (entry.handle.id != 0 && m_textureManager != nullptr) {
      m_textureManager->unload(entry.handle);
    }
  }
  m_entries.clear();
}

void ThumbnailService::notifyPendingUpload() {
  std::vector<PendingUploadCallback> callbacks;
  callbacks.reserve(m_pendingListeners.size());
  for (const auto& [id, listener] : m_pendingListeners) {
    (void)id;
    if (listener.callback) {
      callbacks.push_back(listener.callback);
    }
  }

  for (auto& callback : callbacks) {
    callback();
  }
}

void ThumbnailService::notifyReady(const RequestKey& key, TextureHandle handle) {
  std::vector<std::pair<std::uint64_t, ReadyCallback>> callbacks;
  for (const auto& [id, listener] : m_readyListeners) {
    if (listener.key == key && listener.callback) {
      callbacks.emplace_back(id, listener.callback);
    }
  }

  for (const auto& [id, callback] : callbacks) {
    const auto it = m_readyListeners.find(id);
    if (it == m_readyListeners.end()) {
      continue;
    }
    m_readyListeners.erase(it);
    callback(key.path, handle);
  }
}

void ThumbnailService::workerLoop(Lane& lane, std::size_t slot) {
  const bool outside = &lane == &m_outside;
  while (true) {
    Lane::Queued job;
    {
      std::unique_lock<std::mutex> lock(m_queueMutex);
      if (!lane.cv.wait_for(lock, IdleWorkerSlots::kIdleExit, [this, &lane]() {
            return m_shutdown.load() || !lane.visible.empty() || !lane.prefetch.empty();
          })) {
        lane.workers->exited(slot);
        return;
      }
      if (m_shutdown.load()) {
        return;
      }
      // Copies of released, finished, moved or already started keys are stale: skip them.
      bool found = false;
      while (!found && (!lane.visible.empty() || !lane.prefetch.empty())) {
        auto& queue = lane.visible.empty() ? lane.prefetch : lane.visible;
        const bool visible = &queue == &lane.visible;
        job = std::move(queue.front());
        queue.pop_front();
        if (visible) {
          lane.visibleQueued.erase(job.key);
        }
        found = m_inFlight.contains(job.key) && &laneOf(job.key) == &lane && m_running.insert(job.key).second;
      }
      if (!found) {
        continue;
      }
    }

    auto pixels = (outside ? m_outsideResolver : m_resolver)(job.key.path, job.key.targetPx);
    if (!pixels && !outside && m_outsideResolver) {
      std::scoped_lock lock(m_queueMutex);
      m_running.erase(job.key);
      m_rerun.erase(job.key); // the outside run reads the file as it is then
      if (m_canceled.erase(job.key) > 0) {
        forget(job.key);
      } else if (!m_shutdown.load()) {
        m_outsideKeys.insert(job.key);
        queueIn(m_outside, job.key, job.priority);
      }
      continue;
    }

    DecodedJob result;
    result.key = job.key;
    if (pixels) {
      result.rgba = std::move(pixels->rgba);
      result.width = pixels->width;
      result.height = pixels->height;
    } else {
      result.failed = true;
    }
    pushResult(std::move(result));
  }
}
