#include "shelf/shelf_store.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/freedesktop_thumbnails.h"
#include "protocols/async_file_writer.h"
#include "net/uri.h"
#include "util/file_utils.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <glib.h>
#include <set>
#include <utility>

namespace shelf {
  namespace fs = std::filesystem;
  namespace {
    fs::path state() { return fs::path(FileUtils::stateDir()) / "shelf.json"; }
    fs::path payloads() { return fs::path(xdg::dataHome()) / "andromeda" / "shelf"; }
    using Details = std::map<fs::path, Detail>;

    Reason overLimit(std::string_view mime) {
      if (mime.starts_with("image/")) return Reason::ImageTooLarge;
      return mime == uri::kUriListMime ? Reason::Refused : Reason::TextTooLarge;
    }

    Details describeAll(const std::vector<std::pair<fs::path, bool>>& paths) {
      Details details;
      for (const auto& [path, capture] : paths) details.emplace(path, describe(path, capture));
      return details;
    }

    std::vector<std::pair<fs::path, bool>> describable(const HeldFiles& files, const Details& known,
                                                       const std::set<fs::path>& busy) {
      std::vector<std::pair<fs::path, bool>> todo;
      std::set<fs::path> owned;
      for (const auto& capture : files.captures()) owned.insert(capture.path);
      for (const auto& entry : files.entries()) {
        if (!known.contains(entry.path) && !busy.contains(entry.path)) {
          todo.emplace_back(entry.path, owned.contains(entry.path));
        }
      }
      return todo;
    }

    struct Loaded {
      HeldFiles files;
      bool changed = false;
      Details details;
      std::set<fs::path> away;
    };
  }

  struct Store::Import {
    Paths paths;
    std::vector<Capture> captures;
    std::vector<Capture> imported;
    Details details;
    Reason refusal = Reason::None;
    bool web = false;
  };

  Store::Store(Notice notice, std::function<void()> changed)
      : m_file(state()), m_notice(std::move(notice)), m_changed(std::move(changed)) {}

  Store::~Store() {
    m_alive.reset();
    for (const auto& [_, id] : m_watches) m_dirs->unwatch(id);
    if (m_dirty) flush();
  }

  void Store::start(DirectoryWatcher& dirs) {
    m_dirs = &dirs;
    BlockingPool::instance().run<Loaded>(
      m_alive, [file = m_file] {
        bool trusted = false;
        auto files = HeldFiles::read(file, payloads(), &trusted);
        // After a read error the manifest may still be good: nothing is touched.
        if (!file.unreadable()) recoverImports(payloads(), files, trusted);
        auto found = look(files.entries());
        const bool moved = files.onDrives(found.drives);
        auto removed = files.remove(found.gone, std::time(nullptr));
        const auto expired = purge(payloads(), files.captures(), std::time(nullptr));
        files.forget(expired);
        auto details = describeAll(describable(files, {}, {}));
        return Loaded{std::move(files), moved || !removed.empty() || !expired.empty(), std::move(details),
                      std::move(found.away)};
      }, [this](Loaded result) {
        m_files = std::move(result.files);
        m_details = std::move(result.details);
        m_away = std::move(result.away);
        m_ready = true;
        if (result.changed) changed();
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
    if (!locked) return;
    ++m_epoch;
    // A drop that lands after the lock must not take items out of the next session's view.
    if (m_out) m_out->ids.clear();
  }

  void Store::validate() {
    if (!enabled()) return;
    if (std::exchange(m_validating, true)) {
      m_validateAgain = true;
      return;
    }
    std::vector<fs::path> held;
    for (const auto& item : m_files.entries()) held.push_back(item.path);
    BlockingPool::instance().run<Presence>(
      held, m_alive, [snapshot = m_files.entries()] { return look(snapshot); },
      [this](auto found) {
        m_validating = false;
        // Files whose drive came back: their facts are read again and their folders watched again.
        const bool back = std::ranges::any_of(m_away, [&](const auto& path) { return !found.away.contains(path); });
        std::erase_if(m_details, [&](const auto& entry) {
          return m_away.contains(entry.first) && !found.away.contains(entry.first);
        });
        m_away = std::move(found.away);
        const bool moved = m_files.onDrives(found.drives);
        if (!m_files.remove(found.gone, std::time(nullptr)).empty() || moved || back) changed();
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

  const std::vector<std::string>& Store::acceptedTypes() {
    static const std::vector<std::string> types{uri::kUriListMime, "image/png", "image/jpeg", "image/webp",
                                                kMozUrlMime, kPlainUtf8Mime, kPlainMime, kUtf8StringMime, kHtmlMime};
    return types;
  }

  const Detail& Store::detail(const fs::path& path) const {
    static const Detail none;
    const auto it = m_details.find(path);
    return it == m_details.end() ? none : it->second;
  }

  Payload Store::payload(const std::vector<Id>& ids) const {
    std::vector<Source> items;
    for (const Id id : ids) {
      const auto held = std::ranges::find(m_files.entries(), id, &Held::id);
      if (held == m_files.entries().end()) continue;
      const auto& facts = detail(held->path);
      items.push_back({facts.kind, held->path, facts.url, facts.title});
    }
    return payloadOf(std::move(items));
  }

  DragAndDrop::Receiver Store::receiver(std::function<bool(float, float)> contains, std::function<void(bool)> settled) {
    return {
        .accepted = acceptedTypes(),
        .contains = std::move(contains),
        .limit = [](std::string_view mime) { const auto limit = byteLimit(mime); return limit == 0 ? limit : limit + 1; },
        .begin = [this, alive = std::weak_ptr(m_alive)] {
          const auto drop = std::make_shared<bool>(false);
          m_drop = drop;
          const auto listed = std::make_shared<std::string>();
          return [this, alive, drop, listed, epoch = alive.expired() ? 0 : m_epoch]
                 (std::string mime, std::string data, std::function<void(bool)> done, std::function<void()> fallback) {
            *drop = true;
            if (alive.expired() || !canReceive() || epoch != m_epoch) return done(false);
            if (mime == uri::kUriListMime) {
              *listed = data;
              if (fallback) fallback = [drop, next = std::move(fallback)] { *drop = false; next(); };
            } else if (!listed->empty() && (mime == kPlainMime || mime == kPlainUtf8Mime || mime == kUtf8StringMime)) {
              mime = uri::kUriListMime;
              data = std::move(*listed);
              fallback = {};
            }
            accept(std::move(mime), std::move(data), std::move(done), std::move(fallback));
          };
        },
        .settled = [this, alive = std::weak_ptr(m_alive), settled = std::move(settled)](bool ok) {
          if (!alive.expired()) {
            const auto drop = std::exchange(m_drop, nullptr);
            if (!ok && enabled() && !(drop && *drop)) m_notice(Reason::Refused, {}, {});
          }
          if (settled) settled(ok);
        },
        .tooLarge = [this, alive = std::weak_ptr(m_alive)](std::string_view mime) {
          if (alive.expired() || !enabled()) return;
          if (m_drop) *m_drop = true;
          m_notice(overLimit(mime), {}, {});
        },
    };
  }

  void Store::paste(std::string mime, std::string bytes) {
    accept(std::move(mime), std::move(bytes), [](bool) {});
  }

  void Store::accept(std::string mime, std::string bytes, std::function<void(bool)> done,
                     std::function<void()> fallback) {
    if (!enabled()) return done(false);
    const auto limit = byteLimit(mime);
    if (limit == 0 || bytes.empty() || bytes.size() > limit) {
      m_notice(limit != 0 && !bytes.empty() ? overLimit(mime) : Reason::Refused, {}, {});
      return done(false);
    }
    const auto result = std::make_shared<Import>();
    auto ready = [this, alive = std::weak_ptr(m_alive), result, epoch = m_epoch, done = std::move(done)](bool success) {
      if (alive.expired()) return done(false);
      for (const auto& capture : result->imported) m_files.keep(capture, std::time(nullptr));
      for (auto& [path, facts] : result->details) m_details.insert_or_assign(path, std::move(facts));
      if (!enabled() || epoch != m_epoch) {
        if (!result->imported.empty()) changed();
        return done(false);
      }
      if (!success || result->paths.empty()) {
        m_notice(result->refusal == Reason::None ? Reason::Refused : result->refusal, {}, {});
        return done(false);
      }
      if (std::ranges::any_of(result->captures, [](const auto& item) { return item.deleting(); })) {
        m_notice(Reason::SomeRefused, {}, {});
        return done(false);
      }
      const auto evicted = m_files.park(result->paths, std::time(nullptr));
      const bool held = !result->paths.empty() && std::ranges::all_of(result->paths, [this](const auto& path) { return m_files.has(path); });
      if (!evicted.empty()) m_notice(Reason::Unpinned, evicted.front().filename().string(), {});
      changed();
      validate(); // records the drives of the new files
      if (!held) m_notice(Reason::SomeRefused, {}, {});
      else if (result->refusal != Reason::None) m_notice(result->refusal, {}, {});
      if (!held || (result->imported.empty() && result->captures.empty())) return done(held);

      // Raw drops own bytes, not just a reference. Do not let the source finish before the manifest
      // records the new capture. This bypasses the regular debounce without blocking the shell.
      flush([this, alive, epoch, imported = result->imported, paths = std::move(result->paths),
             done = std::move(done)](bool saved) {
        if (alive.expired()) return done(false);
        if (saved && !imported.empty()) {
          andromeda::runFileOpAsync([imported] {
            bool settled = true;
            for (const auto& capture : imported) settled = settleImport(payloads(), capture) && settled;
            return settled;
          }, {});
        }
        done(saved && enabled() && epoch == m_epoch &&
             std::ranges::all_of(paths, [this](const auto& path) { return m_files.has(path); }));
      });
    };
    if (mime == uri::kUriListMime) {
      const auto list = std::make_shared<std::string>(bytes);
      const auto dropped = uri::localPaths(bytes, true);
      BlockingPool::instance().run<bool>(
        dropped, m_alive, [result, data = std::move(bytes), captures = m_files.captures()]() mutable {
          auto paths = uri::localPaths(data, true);
          if (paths.empty()) {
            const auto urls = uri::parseUriList(data);
            result->web = !urls.empty() && std::ranges::all_of(urls, [](const auto& url) { return isWebUrl(url); });
            if (!result->web) result->refusal = Reason::OnlyWeb;
          }
          if (paths.empty() || paths.size() > kLimit) return false;
          for (const auto& path : paths) {
            std::error_code ec;
            if (!validPath(path) || !fs::exists(fs::symlink_status(path, ec))) return false;
          }
          std::erase_if(captures, [&](const auto& item) { return !std::ranges::contains(paths, item.path); });
          std::vector<std::pair<fs::path, bool>> facts;
          for (const auto& path : paths) {
            facts.emplace_back(path, std::ranges::contains(captures, path, &Capture::path));
          }
          result->details = describeAll(facts);
          result->captures = std::move(captures);
          result->paths = std::move(paths);
          return true;
        }, [this, alive = std::weak_ptr(m_alive), result, list, epoch = m_epoch, ready = std::move(ready),
            fallback = std::move(fallback)](bool success) {
          if (!result->web || alive.expired() || !enabled() || epoch != m_epoch) return ready(success);
          if (fallback) return fallback();
          importPieces(uri::kUriListMime, std::move(*list), result, ready);
        });
    } else {
      importPieces(std::move(mime), std::move(bytes), result, std::move(ready));
    }
  }

  void Store::importPieces(std::string mime, std::string bytes, std::shared_ptr<Import> result,
                           std::function<void(bool)> finish) {
    andromeda::runFileOpAsync([result, mime = std::move(mime), bytes = std::move(bytes)] {
      std::vector<Piece> pieces;
      if (mime.starts_with("image/")) pieces.push_back({mime, bytes});
      else pieces = intake(mime, bytes, result->refusal);
      for (const auto& piece : pieces) {
        bool full = false;
        auto capture = importData(payloads(), piece.mime, piece.bytes, std::time(nullptr), &full);
        if (!capture) {
          result->refusal = full ? Reason::Full : Reason::Refused;
          break;
        }
        result->paths.push_back(capture->path);
        result->details.insert_or_assign(capture->path, describe(capture->path, true));
        result->imported.push_back(std::move(*capture));
      }
      return !result->paths.empty();
    }, std::move(finish));
  }

  void Store::describeHeld() {
    auto todo = describable(m_files, m_details, m_describing);
    if (todo.empty()) return;
    std::vector<fs::path> described;
    for (const auto& [path, capture] : todo) {
      m_describing.insert(path);
      described.push_back(path);
    }
    BlockingPool::instance().run<Details>(
        described, m_alive, [todo = std::move(todo)] { return describeAll(todo); }, [this](Details found) {
          bool added = false;
          for (auto& [path, facts] : found) {
            m_describing.erase(path);
            if (!m_files.has(path)) continue;
            m_details.insert_or_assign(path, std::move(facts));
            added = true;
          }
          if (added) m_changed();
        });
  }

  void Store::remove(const std::vector<Id>& ids) {
    if (enabled()) complete(m_files.remove(ids, std::time(nullptr)));
  }

  void Store::clear() {
    if (!enabled()) return;
    m_file.removeCopies();
    remove(m_files.ids());
    changed(); // a damaged manifest loads as an empty Shelf and still names what was on it
  }

  bool Store::dragOut(DragAndDrop& dnd, wl_surface* origin, std::uint32_t serial, std::vector<Id> ids, Payload payload,
                      wl_surface* icon, std::function<void()> settled) {
    if (m_out || dnd.dragging() || origin == nullptr || payload.mimes.empty()) return false;
    auto transfer = m_out = std::make_shared<Transfer>();
    transfer->ids = std::move(ids);
    auto receipt = [this, alive = std::weak_ptr(m_alive), transfer, settled = std::move(settled)](
                       bool performed, bool finished, std::uint32_t action) {
      if (alive.expired() || transfer != m_out) return;
      if (enabled()) complete(transfer->finish(m_files, performed, finished, action, std::time(nullptr)));
      DeferredCall::callLaterIfAlive(m_alive, [this, transfer, settled] {
        if (transfer != m_out) return;
        m_out.reset();
        if (settled) settled();
      });
    };
    if (dnd.startDrag(origin, serial, {
            .mimeTypes = std::move(payload.mimes), .data = std::move(payload.data), .dataLater = std::move(payload.later),
            .actions = DragAndDrop::Copy, .icon = icon, .receipt = receipt,
        })) {
      return true;
    }
    receipt(false, false, DragAndDrop::None);
    return false;
  }

  bool Store::outgoing(std::uint32_t id, bool own, bool ended, bool dropped, bool alt) {
    if (!m_out || !((own && !ended) || m_out->drag == id)) return false;
    if (ended) {
      m_out->release(id, dropped, alt);
    } else if (m_out->drag != id) {
      m_out->drag = id;
      static const bool trace = std::getenv("DESK_SHELF_GEOMETRY") != nullptr;
      if (trace) std::fprintf(stderr, "shelf outgoing-drag active\n");
    }
    return true;
  }

  void Store::complete(Undo removed) {
    if (removed.empty()) return;
    changed();
    m_notice(Reason::Removed, {}, [this, alive = std::weak_ptr(m_alive), epoch = m_epoch, removed = std::move(removed)] {
      if (alive.expired() || !enabled() || epoch != m_epoch) return;
      if (m_files.restore(removed) > 0) changed();
      else m_notice(Reason::NotRestored, {}, {});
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
    std::vector<fs::path> shown;
    for (const auto& item : visible) shown.push_back(item.path);
    BlockingPool::instance().run<std::vector<std::string>>(shown, m_alive, [visible = std::move(visible)] {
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
    std::erase_if(m_details, [this](const auto& entry) { return !m_files.has(entry.first); });
    describeHeld();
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
    andromeda::writeFileAsync(m_file.path(), {}, [file = m_file, snapshot = m_files](const auto& path, const auto&) {
      // Synced: the manifest alone knows which captures the Shelf owns.
      return path.is_absolute()
          && file.write(snapshot.encode(), {.fileMode = 0600, .dirMode = 0700, .synced = true});
    }, [this, alive = std::weak_ptr(m_alive), done = std::move(done)](bool ok) {
      if (!alive.expired() && !ok) {
        m_dirty = true;
        if (!m_locked) m_notice(Reason::NotSaved, {}, {});
      }
      if (done) done(ok);
    });
  }
}
