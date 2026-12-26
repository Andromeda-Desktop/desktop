#include "live_index.h"

#include "extract.h"
#include "folder_reader.h"

#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <ctime>
#include <random>
#include <unordered_map>
#include <vector>

namespace andromeda::index {

  namespace {
    constexpr std::uint32_t kWatchMask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE
        | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR | IN_DONT_FOLLOW | IN_EXCL_UNLINK;
    constexpr std::int64_t kNanosPerDay = 86'400LL * 1'000'000'000LL;

    // Each watch keeps its folder's inode in kernel memory (about 1 KB). The sweep finds changes in the other folders.
    constexpr std::size_t kMaxWatches = 50'000;

    std::int64_t recentSince() {
      return static_cast<std::int64_t>(std::time(nullptr)) * 1'000'000'000LL - LiveIndex::kRecentDays * kNanosPerDay;
    }

    std::chrono::steady_clock::time_point deadline(std::chrono::milliseconds budget) {
      return budget == std::chrono::milliseconds::max() ? std::chrono::steady_clock::time_point::max()
                                                        : std::chrono::steady_clock::now() + budget;
    }

    std::string join(const std::string& folder, const std::string& name) {
      return folder.ends_with('/') ? folder + name : folder + "/" + name;
    }
  } // namespace

  // Not the first folder: a program that never runs long would read the same ones again each time.
  LiveIndex::LiveIndex(IndexDb& db, const std::vector<std::filesystem::path>& roots)
      : m_db(db), m_rereadFrom(std::random_device{}()) {
    for (const std::filesystem::path& root : roots) {
      addRoot(root, false);
    }
  }

  void LiveIndex::addRoot(const std::filesystem::path& path, bool opened) {
    struct stat st {};
    const bool read = stat(path.c_str(), &st) == 0;
    m_roots.push_back({.path = path.string(), .device = read ? st.st_dev : 0, .opened = opened});
  }

  bool LiveIndex::setRoots(const SearchRoots& roots) {
    // The kernel drops the watches of an unmounted drive: an opened drive whose root lost its watch was taken out, and
    // the one there now may be another.
    readEvents();
    m_db.begin();
    for (const Root& root : m_roots) {
      const auto id = m_db.idOf(root.path);
      if (std::ranges::contains(root.opened ? roots.opened : roots.kept, std::filesystem::path(root.path))
          && (!root.opened || (id && m_watchOf.contains(*id)))) {
        continue;
      }
      const std::string below = join(root.path, "");
      const auto gone = [&](const std::string& path) { return path == root.path || path.starts_with(below); };
      std::erase_if(m_dirty, [&](const auto& item) { return gone(item.second.path); });
      std::erase_if(m_byWatch, [&](const auto& item) {
        if (!gone(item.second.path)) {
          return false;
        }
        inotify_rm_watch(m_fd, item.first);
        m_watchOf.erase(item.second.id);
        return true;
      });
      m_db.removeTree(root.path);
    }
    bool written = m_db.commit();
    std::vector<std::filesystem::path> all = roots.kept;
    all.insert(all.end(), roots.opened.begin(), roots.opened.end());
    written = m_db.setRoots(all) && written;
    m_roots.clear();
    for (const std::filesystem::path& root : roots.kept) {
      addRoot(root, false);
    }
    for (const std::filesystem::path& root : roots.opened) {
      addRoot(root, true);
    }
    for (const Root& root : m_roots) {
      if (const auto id = m_db.idOf(root.path); id && !m_watchOf.contains(*id)) {
        watch(*id, root.path);
        markDirty(*id, root.path);
      }
    }
    return written;
  }

  const LiveIndex::Root* LiveIndex::rootOf(const std::string& path) const {
    const Root* best = nullptr;
    for (const Root& root : m_roots) {
      if ((path == root.path || path.starts_with(join(root.path, ""))) && (best == nullptr || root.path.size() > best->path.size())) {
        best = &root;
      }
    }
    return best;
  }

  LiveIndex::~LiveIndex() {
    if (m_fd >= 0) {
      close(m_fd);
    }
  }

  int LiveIndex::start() {
    m_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (m_fd < 0) {
      return -1;
    }
    std::vector<Folder> recent;
    for (Folder& folder : m_db.folders()) {
      const bool top = std::ranges::any_of(m_roots, [&](const Root& root) {
        return folder.path == root.path || folder.path == join(root.path, "Desktop")
            || folder.path == join(root.path, "Documents") || folder.path == join(root.path, "Downloads");
      });
      if (top) {
        watch(folder.id, folder.path);
        // Read once: which of its folders are skipped may have changed with this version.
        markDirty(folder.id, folder.path);
      } else if (folder.mtime >= recentSince()) {
        recent.push_back(std::move(folder));
      }
    }
    std::ranges::sort(recent, std::ranges::greater{}, &Folder::mtime);
    for (const Folder& folder : recent) {
      watch(folder.id, folder.path);
    }
    return m_fd;
  }

  void LiveIndex::watch(std::int64_t id, const std::string& path) {
    if (m_byWatch.size() >= kMaxWatches
        && std::ranges::none_of(m_roots, [&](const Root& root) { return root.path == path; })) {
      return;
    }
    const int wd = inotify_add_watch(m_fd, path.c_str(), kWatchMask);
    if (wd >= 0) {
      // inotify gives a renamed folder its old wd: the new row takes the watch, so unwatching the old row keeps it.
      if (const auto old = m_byWatch.find(wd); old != m_byWatch.end() && old->second.id != id) {
        m_watchOf.erase(old->second.id);
      }
      m_byWatch[wd] = {id, path};
      m_watchOf[id] = wd;
    }
  }

  void LiveIndex::unwatch(std::int64_t id) {
    if (const auto it = m_watchOf.find(id); it != m_watchOf.end()) {
      inotify_rm_watch(m_fd, it->second);
      m_byWatch.erase(it->second);
      m_watchOf.erase(it);
    }
  }

  void LiveIndex::readEvents() {
    alignas(inotify_event) std::array<char, 64 * 1024> buffer{};
    while (true) {
      const ssize_t n = read(m_fd, buffer.data(), buffer.size());
      if (n <= 0) {
        return;
      }
      for (ssize_t offset = 0; offset < n;) {
        const auto* event = reinterpret_cast<const inotify_event*>(buffer.data() + offset);
        offset += static_cast<ssize_t>(sizeof(inotify_event) + event->len);
        if ((event->mask & IN_Q_OVERFLOW) != 0) {
          markChanged();
          // A file written in place does not change its folder's time.
          for (const auto& [wd, folder] : m_byWatch) {
            markDirty(folder.id, folder.path);
          }
          continue;
        }
        const auto it = m_byWatch.find(event->wd);
        if (it == m_byWatch.end()) {
          continue;
        }
        if ((event->mask & IN_IGNORED) != 0) {
          m_watchOf.erase(it->second.id);
          m_byWatch.erase(it);
          continue;
        }
        // A folder that moved or vanished is settled by rescanning its parent; its own events name it only.
        if ((event->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT)) == 0) {
          markDirty(it->second.id, it->second.path);
        }
      }
    }
  }

  void LiveIndex::markDirty(std::int64_t id, const std::string& path, bool added) {
    const Root* root = rootOf(path);
    const auto [it, fresh] =
        m_dirty.try_emplace({root != nullptr && root->opened, id}, Dirty{.path = path, .added = added});
    if (!fresh && it->second.path != path) {
      it->second = {.path = path, .added = added}; // a new folder got the number of one that is gone
    }
  }

  bool LiveIndex::flush(std::chrono::milliseconds budget) {
    if (m_dirty.empty()) {
      return true;
    }
    const auto until = deadline(budget);
    std::vector<decltype(m_dirty)::node_type> read;
    m_db.begin();
    do {
      read.push_back(m_dirty.extract(m_dirty.begin()));
      rescan(read.back().key().second, read.back().mapped());
    } while (!m_dirty.empty() && !m_db.failed() && std::chrono::steady_clock::now() < until);
    m_writeFailed = !m_db.commit();
    if (m_writeFailed) {
      for (auto& folder : read) {
        m_dirty.insert(std::move(folder));
      }
    }
    return m_dirty.empty();
  }

  void LiveIndex::sweep() {
    markChanged();
    flush();
  }

  void LiveIndex::markChanged() {
    // An overflow lost events in folders a running sweep already passed: compare every folder again.
    m_sweepFolders = {};
    m_sweep = SweepState::Idle;
    beginSweep();
    while (!sweepSlice(std::chrono::milliseconds::max())) {
    }
  }

  void LiveIndex::beginSweep(std::size_t reread) {
    if (m_sweep == SweepState::Running) {
      return;
    }
    m_sweepFolders = m_db.folders();
    m_sweepNext = 0;
    m_sweep = SweepState::Running;
    m_rereadFrom = m_sweepFolders.empty() ? 0 : m_rereadFrom % m_sweepFolders.size();
    m_rereadEnd = std::min(m_rereadFrom + reread, m_sweepFolders.size());
  }

  bool LiveIndex::sweepSlice(std::chrono::milliseconds budget) {
    if (m_sweep == SweepState::Idle) {
      return true;
    }
    const auto until = deadline(budget);
    // The clock is read for each folder: on a busy disk one cold read can take longer than the budget.
    for (bool any = false; m_sweepNext < m_sweepFolders.size(); ++m_sweepNext, any = true) {
      if (any && std::chrono::steady_clock::now() >= until) {
        return false;
      }
      const Folder& folder = m_sweepFolders[m_sweepNext];
      // A flush between slices may have removed this folder and handed its id to a new row: check it still is ours.
      if ((mtimeOf(folder.path) != folder.mtime || rereads(m_sweepNext)) && m_db.idOf(folder.path) == folder.id) {
        markDirty(folder.id, folder.path);
      }
    }
    m_rereadFrom = m_rereadEnd;
    m_sweepFolders = {};
    m_sweep = SweepState::Idle;
    return true;
  }

  bool LiveIndex::rereads(std::size_t position) const {
    const Folder& folder = m_sweepFolders[position];
    if (position < m_rereadFrom || position >= m_rereadEnd || m_watchOf.contains(folder.id)) {
      return false;
    }
    const Root* root = rootOf(folder.path);
    return root != nullptr && !root->opened;
  }

  void LiveIndex::rescan(std::int64_t id, const Dirty& folder) {
    const std::string& path = folder.path;
    const Root* root = rootOf(path);
    // Its row may have gone with the folder above it since it was marked.
    if (root == nullptr || m_db.idOf(path) != id) {
      return;
    }
    const bool isRoot = path == root->path;
    // Taken before the folder is read: a change while it is read gives it a newer time, and the next sweep sees that.
    const std::int64_t mtime = mtimeOf(path);
    std::vector<DiskEntry> entries;
    const FolderRead read = readFolder(path, isRoot, root->device, entries);
    if (read == FolderRead::Missing) {
      // The parent's rescan removes the row; only the watch goes here.
      unwatch(id);
      return;
    }
    if (!isRoot) {
      m_db.setType(id, read == FolderRead::Repo ? EntryType::Repo : EntryType::Folder);
    }
    std::unordered_map<std::string, Child> known;
    for (Child& child : m_db.children(id)) {
      known.emplace(child.name, std::move(child));
    }
    // A skip marker that appeared empties the folder in the index: `entries` is empty.
    for (const DiskEntry& entry : entries) {
      const auto it = known.find(entry.name);
      if (it != known.end() && it->second.isDir == entry.isDir) {
        if (it->second.mtime != entry.mtime || it->second.size != entry.size) {
          m_db.update(it->second.id, it->second.isDir ? it->second.mtime : entry.mtime, entry.size);
        }
        known.erase(it);
        continue;
      }
      if (it != known.end()) {
        unwatch(it->second.id);
        m_db.removeTree(it->second.id);
        known.erase(it);
      }
      // A new folder: its stored time stays 0 until its own rescan below, so a sweep never skips it.
      const std::int64_t childId = m_db.add(id, entry.name, entry.isDir ? 0 : entry.mtime, entry.size,
                                            entry.isDir ? EntryType::Folder : EntryType::File);
      if (entry.isDir) {
        const std::string childPath = join(path, entry.name);
        // Watched before it is read, so no change is lost; an unpacked tree of old folders keeps no watches.
        watch(childId, childPath);
        markDirty(childId, childPath, true);
      } else if (root->opened && extractable(entry.name)) {
        m_db.keepNameOnly(childId);
      }
    }
    for (const auto& [name, child] : known) {
      if (child.isDir) {
        unwatch(child.id);
      }
      m_db.removeTree(child.id);
    }
    m_db.update(id, mtime, 0);
    if (folder.added && mtime < recentSince()) {
      unwatch(id);
    }
  }

} // namespace andromeda::index
