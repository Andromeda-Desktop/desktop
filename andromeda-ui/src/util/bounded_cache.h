#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <list>
#include <mutex>
#include <optional>
#include <source_location>
#include <unordered_map>
#include <utility>
#include <vector>

// A cache's name, such as "launcher.thumbnails"; only a constant expression converts.
struct CacheName {
  consteval CacheName(const char* name) : text(name) {}
  const char* text;
};

struct CacheUsage {
  const char* name;
  std::size_t entries;
  std::size_t bytes;
  std::size_t entryLimit; // std::numeric_limits<std::size_t>::max(): no cap
  std::size_t byteLimit;
  const char* file; // the source file that made it
};

enum class CacheRelease : std::uint8_t { ByOwner, UnderPressure };

// The process's list of live BoundedCaches: a cache is on it from the end of its construction to its destruction.
class BoundedCacheList {
public:
  BoundedCacheList(const BoundedCacheList&) = delete;
  BoundedCacheList& operator=(const BoundedCacheList&) = delete;

  // Largest first. The counts are atomic, so a cache another thread owns may be listed; its limits are set once.
  [[nodiscard]] static std::vector<CacheUsage> usage() {
    std::vector<CacheUsage> out;
    {
      const std::scoped_lock lock(s_mutex);
      for (const BoundedCacheList* cache = s_head; cache != nullptr; cache = cache->m_next) {
        out.push_back(cache->ownUsage());
      }
    }
    std::ranges::stable_sort(out, std::ranges::greater{}, &CacheUsage::bytes);
    return out;
  }

  // Empties every CacheRelease::UnderPressure cache. Main thread, GL context current.
  static void releaseUnderPressure() {
    std::vector<BoundedCacheList*> released;
    {
      const std::scoped_lock lock(s_mutex);
      for (BoundedCacheList* cache = s_head; cache != nullptr; cache = cache->m_next) {
        if (cache->m_release == CacheRelease::UnderPressure) {
          released.push_back(cache);
        }
      }
    }
    for (BoundedCacheList* cache : released) {
      cache->releaseAll();
    }
  }

protected:
  BoundedCacheList(CacheName name, CacheRelease release, std::source_location where)
      : m_name(name.text), m_file(where.file_name()), m_release(release) {}
  ~BoundedCacheList() = default;

  void publish(std::size_t entries, std::size_t bytes) noexcept {
    m_entryCount.store(entries, std::memory_order_relaxed);
    m_byteCount.store(bytes, std::memory_order_relaxed);
  }
  [[nodiscard]] CacheUsage usageWith(std::size_t entryLimit, std::size_t byteLimit) const noexcept {
    return {m_name, m_entryCount.load(std::memory_order_relaxed), m_byteCount.load(std::memory_order_relaxed),
            entryLimit, byteLimit, m_file};
  }

  void link() {
    const std::scoped_lock lock(s_mutex);
    m_next = s_head;
    if (s_head != nullptr) {
      s_head->m_previous = this;
    }
    s_head = this;
  }

  void unlink() {
    const std::scoped_lock lock(s_mutex);
    (m_previous != nullptr ? m_previous->m_next : s_head) = m_next;
    if (m_next != nullptr) {
      m_next->m_previous = m_previous;
    }
  }

private:
  [[nodiscard]] virtual CacheUsage ownUsage() const = 0;
  virtual void releaseAll() = 0;

  static inline constinit std::mutex s_mutex;
  static inline constinit BoundedCacheList* s_head = nullptr;
  BoundedCacheList* m_previous = nullptr;
  BoundedCacheList* m_next = nullptr;
  const char* m_name;
  const char* m_file;
  std::atomic<std::size_t> m_entryCount{0};
  std::atomic<std::size_t> m_byteCount{0};
  const CacheRelease m_release;
};

// Memory whose owner cannot hand single entries to a BoundedCache (a glyph atlas page), listed with the caches. The
// owner reports its size on every change.
class ReportedCache final : public BoundedCacheList {
public:
  ReportedCache(CacheName name, std::size_t byteLimit, std::source_location where = std::source_location::current())
      : BoundedCacheList(name, CacheRelease::ByOwner, where), m_byteLimit(byteLimit) {
    link();
  }
  ~ReportedCache() { unlink(); }

  void report(std::size_t entries, std::size_t bytes) noexcept { publish(entries, bytes); }

private:
  [[nodiscard]] CacheUsage ownUsage() const override {
    return usageWith(std::numeric_limits<std::size_t>::max(), m_byteLimit);
  }
  void releaseAll() override {}

  const std::size_t m_byteLimit;
};

// An LRU map with an entry cap and a byte cap; the one owner of bounded caches. Not thread-safe.
// A caller that reads with peek() only gets insertion order: the oldest entry leaves first, at the cost of a lookup.
// The evict callback runs for every value that leaves the cache (cap, erase, clear, trim, idle), on the caller's
// thread. It gets the only copy of the key, mutable, so it can wipe it.
template <typename K, typename V, typename Hash = std::hash<K>>
class BoundedCache final : public BoundedCacheList {
public:
  struct Limits {
    std::size_t entries = std::numeric_limits<std::size_t>::max();
    std::size_t bytes = std::numeric_limits<std::size_t>::max();
  };
  using SizeFn = std::function<std::size_t(const V&)>;
  using EvictFn = std::function<void(K&, V&)>;
  using Clock = std::chrono::steady_clock;

  BoundedCache(CacheName name, Limits limits, SizeFn size, EvictFn evict = {},
               CacheRelease release = CacheRelease::ByOwner,
               std::source_location where = std::source_location::current())
      : BoundedCacheList(name, release, where), m_limits(limits), m_size(std::move(size)), m_evict(std::move(evict)) {
    link();
  }
  // Runs no evict callback: an owner with resources to release clears first.
  ~BoundedCache() { unlink(); }

  // Marks the entry most recently used.
  [[nodiscard]] V* find(const K& key) {
    const auto it = m_map.find(key);
    if (it == m_map.end()) {
      return nullptr;
    }
    m_order.splice(m_order.begin(), m_order, it->second.order);
    it->second.lastUsed = Clock::now();
    return &it->second.value;
  }

  [[nodiscard]] const V* peek(const K& key) const {
    const auto it = m_map.find(key);
    return it == m_map.end() ? nullptr : &it->second.value;
  }

  [[nodiscard]] bool contains(const K& key) const { return m_map.contains(key); }

  // Inserts or replaces, then evicts least recently used entries until both caps hold; the new entry always stays,
  // even when it alone is larger than the byte cap.
  V& put(K key, V value) {
    erase(key);
    const std::size_t bytes = m_size(value);
    auto [it, inserted] = m_map.try_emplace(std::move(key), Node{std::move(value), bytes, Clock::now(), {}});
    m_order.push_front(&it->first);
    it->second.order = m_order.begin();
    m_bytes += bytes;
    publish(m_map.size(), m_bytes);
    fit(m_limits, 1);
    return it->second.value;
  }

  // Measures the entry again after its value changed size in place.
  void remeasure(const K& key) {
    const auto it = m_map.find(key);
    if (it == m_map.end()) {
      return;
    }
    m_bytes -= it->second.bytes;
    it->second.bytes = m_size(it->second.value);
    m_bytes += it->second.bytes;
    publish(m_map.size(), m_bytes);
    fit(m_limits, 1);
  }

  // Removes the entry without the evict callback: the caller takes the value back.
  [[nodiscard]] std::optional<V> extract(const K& key) {
    const auto it = m_map.find(key);
    if (it == m_map.end()) {
      return std::nullopt;
    }
    m_bytes -= it->second.bytes;
    m_order.erase(it->second.order);
    auto node = m_map.extract(it);
    publish(m_map.size(), m_bytes);
    return std::move(node.mapped().value);
  }

  bool erase(const K& key) {
    const auto it = m_map.find(key);
    if (it == m_map.end()) {
      return false;
    }
    drop(it, m_evict);
    return true;
  }

  void clear() { fit({0, 0}, 0); }

  // Clears with `evict` in place of the cache's own callback (e.g. after a lost GL context: nothing to unload).
  void clear(const EvictFn& evict) {
    while (!m_order.empty()) {
      drop(m_map.find(*m_order.back()), evict);
    }
  }

  // Evicts entries not used since `cutoff`, oldest first, keeping the `keep` most recently used.
  void evictUnusedBefore(Clock::time_point cutoff, std::size_t keep = 1) {
    while (m_map.size() > keep) {
      const auto it = m_map.find(*m_order.back());
      if (it->second.lastUsed >= cutoff) {
        return;
      }
      drop(it, m_evict);
    }
  }

  // Evicts every entry that `pred(key, value)` selects.
  template <typename P> void eraseIf(P&& pred) {
    for (auto it = m_order.begin(); it != m_order.end();) {
      const auto node = m_map.find(**it);
      ++it;
      if (pred(node->first, std::as_const(node->second.value))) {
        drop(node, m_evict);
      }
    }
  }

  // Memory pressure: evicts down to `limits` without changing the caps.
  void trim(Limits limits) { fit(limits, 0); }

  void setLimits(Limits limits) {
    m_limits = limits;
    fit(m_limits, 0);
  }

  [[nodiscard]] std::size_t size() const noexcept { return m_map.size(); }
  [[nodiscard]] std::size_t bytes() const noexcept { return m_bytes; }
  [[nodiscard]] Limits limits() const noexcept { return m_limits; }

  // Most recently used first.
  template <typename F> void forEach(F&& fn) const {
    for (const K* key : m_order) {
      fn(*key, m_map.find(*key)->second.value);
    }
  }

private:
  using Order = std::list<const K*>;
  struct Node {
    V value;
    std::size_t bytes = 0;
    Clock::time_point lastUsed;
    typename Order::iterator order;
  };
  using Map = std::unordered_map<K, Node, Hash>;

  [[nodiscard]] CacheUsage ownUsage() const override { return usageWith(m_limits.entries, m_limits.bytes); }
  void releaseAll() override { clear(); }

  // Keeps at least `keep` most recently used entries.
  void fit(Limits limits, std::size_t keep) {
    while (m_map.size() > keep && (m_map.size() > limits.entries || m_bytes > limits.bytes)) {
      drop(m_map.find(*m_order.back()), m_evict);
    }
  }

  void drop(typename Map::iterator it, const EvictFn& evict) {
    m_bytes -= it->second.bytes;
    m_order.erase(it->second.order);
    auto node = m_map.extract(it);
    publish(m_map.size(), m_bytes);
    if (evict) {
      evict(node.key(), node.mapped().value);
    }
  }

  Limits m_limits;
  SizeFn m_size;
  EvictFn m_evict;
  Order m_order;
  Map m_map;
  std::size_t m_bytes = 0;
};
