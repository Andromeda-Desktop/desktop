#include "shell/shelf/shelf_store.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/freedesktop_thumbnails.h"
#include "protocols/async_file_writer.h"
#include "shell/dock/dock_drop.h"
#include "util/file_utils.h"

#include <algorithm>
#include <ctime>
#include <glib.h>
#include <set>
#include <utility>

namespace shelf {
  namespace fs = std::filesystem;
  namespace {
    fs::path state() { return fs::path(FileUtils::stateDir()) / "shelf.json"; }
    fs::path payloads() { return fs::path(xdg::dataHome()) / "andromeda" / "shelf"; }
    std::vector<Id> missing(const std::vector<Held>& items) {
      std::vector<Id> ids;
      for (const auto& item : items) {
        std::error_code ec;
        if (fs::symlink_status(item.path, ec).type() == fs::file_type::not_found) ids.push_back(item.id);
      }
      return ids;
    }
    struct Import {
      Paths paths;
      std::vector<Capture> captures;
      std::optional<Capture> capture;
      bool usePayload = false;
    };
  }

  Store::Store(Notice notice, std::function<void()> changed)
      : m_notice(std::move(notice)), m_changed(std::move(changed)) {}

  Store::~Store() {
    m_alive.reset();
    for (const auto& [_, id] : m_watches) m_dirs->unwatch(id);
    if (m_dirty) flush();
  }

  void Store::start(DirectoryWatcher& dirs) {
    m_dirs = &dirs;
    BlockingPool::instance().run<std::pair<HeldFiles, bool>>(
      m_alive, [] {
        bool trusted = false;
        auto files = HeldFiles::read(state(), payloads(), &trusted);
        if (trusted) recoverImports(payloads(), files);
        auto removed = files.remove(missing(files.entries()), std::time(nullptr));
        const auto expired = purge(payloads(), files.captures(), std::time(nullptr));
        files.forget(expired);
        return std::pair{std::move(files), !removed.empty() || !expired.empty()};
      }, [this](auto result) {
        m_files = std::move(result.first);
        m_ready = true;
        if (result.second) changed();
        else { syncWatches(); updateFan(); scheduleExpiry(); m_changed(); }
      });
  }

  void Store::syncWatches() {
    if (!m_dirs || std::exchange(m_syncQueued, true)) return;
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      m_syncQueued = false;
      std::set<fs::path> parents;
      for (const auto& entry : m_files.entries()) parents.insert(entry.path.parent_path());
      std::erase_if(m_watches, [&](const auto& pair) {
        if (parents.erase(pair.first)) return false;
        m_dirs->unwatch(pair.second);
        return true;
      });
      for (const auto& parent : parents) {
        using Event = DirectoryWatcher::Event;
        auto id = m_dirs->watch(parent, [this, parent](Event event, const auto& name, const auto& next) {
          if (event == Event::Gone || event == Event::Overflow) {
            if (event == Event::Gone) m_watches.erase(parent);
            validate();
          } else if (event == Event::Renamed) {
            if (m_files.renamed(parent / name, parent / next)) changed();
          } else if (event == Event::Deleted && m_files.has(parent / name)) validate();
        });
        if (id >= 0) m_watches.emplace(parent, id);
      }
    });
  }

  void Store::setLocked(bool locked) {
    m_locked = locked;
    if (locked) ++m_epoch;
  }

  void Store::validate() {
    if (!enabled()) return;
    if (std::exchange(m_validating, true)) {
      m_validateAgain = true;
      return;
    }
    BlockingPool::instance().run<std::vector<Id>>(
      m_alive, [snapshot = m_files.entries()] { return missing(snapshot); },
      [this](auto ids) {
        m_validating = false;
        if (!m_files.remove(ids, std::time(nullptr)).empty()) changed();
        if (std::exchange(m_validateAgain, false)) validate();
      });
  }

  void Store::remember(std::string output, bool right, double position) {
    if (!enabled()) return;
    m_files.output = std::move(output);
    m_files.right = right;
    m_files.position = std::clamp(position, 0.0, 1.0);
    changed();
  }

  DragAndDrop::Receiver Store::receiver(std::function<bool(float, float)> contains, std::function<void(bool)> settled) {
    return {
        .accepted = {uri::kUriListMime, "image/png", "image/jpeg", "image/webp",
                     "text/plain;charset=utf-8", "text/plain", "UTF8_STRING"},
        .contains = std::move(contains),
        .limit = byteLimit,
        .begin = [this, alive = std::weak_ptr(m_alive)] {
          return [this, alive, epoch = alive.expired() ? 0 : m_epoch]
                 (std::string mime, std::string data, std::function<void(bool)> done, std::function<void()> fallback) {
            if (alive.expired() || !canReceive() || epoch != m_epoch) return done(false);
            accept(std::move(mime), std::move(data), std::move(done), std::move(fallback));
          };
        },
        .settled = std::move(settled),
    };
  }

  void Store::paste(std::string bytes) {
    accept(uri::kUriListMime, std::move(bytes), [](bool) {});
  }

  void Store::accept(std::string mime, std::string bytes, std::function<void(bool)> done,
                     std::function<void()> fallback) {
    if (!enabled() || bytes.empty() || bytes.size() > byteLimit(mime)) {
      if (enabled()) m_notice("No local files to hold", {});
      return done(false);
    }
    const auto result = std::make_shared<Import>();
    auto ready = [this, alive = std::weak_ptr(m_alive), result, epoch = m_epoch, done = std::move(done),
                  fallback = std::move(fallback)](bool success) {
      if (alive.expired()) return done(false);
      if (result->capture) m_files.keep(*result->capture, std::time(nullptr));
      if (!enabled() || epoch != m_epoch) {
        if (result->capture) changed();
        return done(false);
      }
      if (result->usePayload && fallback) return fallback();
      if (!success || result->paths.empty()) {
        m_notice("Couldn't hold this drop", {});
        return done(false);
      }
      if (std::ranges::any_of(result->captures, [](const auto& item) { return item.deleting(); })) {
        m_notice("Some files could not be held", {});
        return done(false);
      }
      const auto evicted = m_files.park(result->paths, std::time(nullptr));
      const bool held = !result->paths.empty() && std::ranges::all_of(result->paths, [this](const auto& path) { return m_files.has(path); });
      if (!evicted.empty()) m_notice("Shelf full. Unpinned " + evicted.front().filename().string(), {});
      changed();
      if (!held) m_notice("Some files could not be held", {});
      if (!held || (!result->capture && result->captures.empty())) return done(held);

      // Raw drops own bytes, not just a reference. Do not let the source finish before the manifest
      // records the new capture. This bypasses the regular debounce without blocking the shell.
      const auto capture = result->capture;
      flush([this, alive, epoch, capture, paths = std::move(result->paths), done = std::move(done)](bool saved) {
        if (alive.expired()) return done(false);
        if (saved && capture) andromeda::runFileOpAsync([capture] { return settleImport(payloads(), *capture); }, {});
        done(saved && enabled() && epoch == m_epoch &&
             std::ranges::all_of(paths, [this](const auto& path) { return m_files.has(path); }));
      });
    };
    if (mime == uri::kUriListMime) {
      BlockingPool::instance().run<bool>(
        m_alive, [result, data = std::move(bytes), captures = m_files.captures()]() mutable {
          auto paths = shell::dock::localPaths(data, true);
          if (paths.empty()) result->usePayload = needsPayload(data);
          if (paths.empty() || paths.size() > kLimit) return false;
          for (const auto& path : paths) {
            std::error_code ec;
            if (!validPath(path) || !fs::exists(fs::symlink_status(path, ec))) return false;
          }
          std::erase_if(captures, [&](const auto& item) { return !std::ranges::contains(paths, item.path); });
          result->captures = std::move(captures);
          result->paths = std::move(paths);
          return true;
        }, std::move(ready));
    } else {
      andromeda::runFileOpAsync([result, mime = std::move(mime), bytes = std::move(bytes)] {
        result->capture = importData(payloads(), mime, bytes, std::time(nullptr));
        if (result->capture) result->paths.push_back(result->capture->path);
        return result->capture.has_value();
      }, std::move(ready));
    }
  }

  void Store::remove(const std::vector<Id>& ids) {
    if (enabled()) complete(m_files.remove(ids, std::time(nullptr)));
  }

  void Store::finish(Transfer& transfer, bool performed, bool finished, std::uint32_t action) {
    if (enabled()) complete(transfer.finish(m_files, performed, finished, action, std::time(nullptr)));
  }

  void Store::complete(Undo removed) {
    if (removed.empty()) return;
    changed();
    m_notice("Removed from Shelf", [this, alive = std::weak_ptr(m_alive), epoch = m_epoch, removed = std::move(removed)] {
      if (alive.expired() || !enabled() || epoch != m_epoch) return;
      if (m_files.restore(removed) > 0) changed();
      else m_notice("Those files could not be restored to Shelf", {});
      validate();
    });
  }

  void Store::updateFan() {
    auto visible = m_files.entries();
    std::stable_partition(visible.begin(), visible.end(), [](const Held& h) {
      auto ext = h.path.extension().string();
      for (auto& c : ext) c = g_ascii_tolower(c);
      return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" || ext == ".avif";
    });
    if (visible.size() > 3) visible.resize(3);
    std::vector<Id> ids;
    for (const auto& item : visible) ids.push_back(item.id);
    if (ids == m_faces) return;
    m_faces = ids;
    ++m_fanRevision;
    m_fan.assign(visible.size(), {});
    if (visible.empty()) return;
    BlockingPool::instance().run<std::vector<std::string>>(m_alive, [visible = std::move(visible)] {
      std::vector<std::string> previews;
      for (const auto& item : visible) previews.push_back(freedesktop_thumbnails::lookup(item.path, 96).value_or("").string());
      return previews;
    }, [this, ids](auto previews) {
      if (ids != m_faces || previews == m_fan) return;
      m_fan = std::move(previews);
      m_changed();
    });
  }

  void Store::scheduleExpiry() {
    m_expiry.stop();
    const auto next = m_files.nextExpiry();
    if (!next || m_purging) return;
    const auto now = std::time(nullptr);
    // One deadline, never a periodic sweep. A failed unlink backs off instead of spinning on an expired entry.
    const Time delay = *next <= now ? 3600 : std::min<Time>(*next - now, kRetention);
    m_expiry.start(std::chrono::seconds(delay), [this] {
      m_purging = true;
      BlockingPool::instance().run<std::vector<Capture>>(
          m_alive, [items = m_files.captures()] { return purge(payloads(), items, std::time(nullptr)); },
          [this](auto expired) {
            m_purging = false;
            if (expired.empty()) return scheduleExpiry();
            m_files.forget(expired);
            changed();
          });
    });
  }

  void Store::changed() {
    scheduleExpiry();
    syncWatches();
    updateFan();
    m_dirty = true;
    if (!m_save.active()) m_save.start(std::chrono::seconds(1), [this] { flush(); });
    m_changed();
  }

  void Store::flush(std::function<void(bool)> done) {
    m_save.stop();
    m_dirty = false;
    andromeda::writeFileAsync(state(), {}, [snapshot = m_files](const auto& path, const auto&) {
      return path.is_absolute() && andromeda::writeFileReplacing(path, snapshot.encode(), 0600, 0700);
    }, [this, alive = std::weak_ptr(m_alive), done = std::move(done)](bool ok) {
      if (!alive.expired() && !ok) {
        m_dirty = true;
        if (!m_locked) m_notice("Couldn't save Shelf", {});
      }
      if (done) done(ok);
    });
  }
}
