#include "live_index.h"

#include "extract.h"

#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace andromeda::index {

  namespace {
    constexpr std::uint32_t kWatchMask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE
        | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR | IN_EXCL_UNLINK;
    // Reported once for each folder between two sweeps: a program may keep a file open and write for hours.
    constexpr std::uint32_t kWriteMask = IN_MODIFY;
    constexpr std::int64_t kNanosPerSecond = 1'000'000'000LL;
    constexpr std::int64_t kNanosPerDay = 86'400LL * kNanosPerSecond;

    // Each watch keeps its folder's inode in kernel memory (1.1 KB). Folders beyond these have their files compared by
    // every sweep. A fifth is kept for folders changed lately.
    constexpr std::size_t kMaxWatches = 50'000;
    constexpr int kFilesAtOnce = 256;
    // An event is applied at most this long after its change.
    constexpr std::int64_t kSeenMargin = 60 * kNanosPerSecond;

    std::int64_t realTime() {
      timespec now{};
      clock_gettime(CLOCK_REALTIME, &now);
      return now.tv_sec * kNanosPerSecond + now.tv_nsec;
    }

    std::int64_t recentSince() { return realTime() - LiveIndex::kRecentDays * kNanosPerDay; }

    // The limit counts the watches of all programs of the user: half of it stays for the others.
    std::size_t mostWatches() {
      std::ifstream file("/proc/sys/fs/inotify/max_user_watches");
      std::size_t limit = 0;
      return file >> limit ? std::min(kMaxWatches, limit / 2) : kMaxWatches;
    }

    std::chrono::steady_clock::time_point deadline(std::chrono::milliseconds budget) {
      return budget == std::chrono::milliseconds::max() ? std::chrono::steady_clock::time_point::max()
                                                        : std::chrono::steady_clock::now() + budget;
    }

    std::string join(const std::string& folder, const std::string& name) {
      return folder.ends_with('/') ? folder + name : folder + "/" + name;
    }

    // Through the open folder: its path may lead to a mount by now. A folder that has a watch gets the new mask.
    int addWatch(int inotify, const ipc::Fd& folder, std::uint32_t mask) {
      return inotify_add_watch(inotify, ("/proc/self/fd/" + std::to_string(folder.get())).c_str(), mask);
    }

    template <typename Map> void shrink(Map& map) {
      auto parts = std::move(map).extract();
      parts.keys.shrink_to_fit();
      parts.values.shrink_to_fit();
      map.replace(std::move(parts.keys), std::move(parts.values));
    }
  } // namespace

  LiveIndex::LiveIndex(IndexDb& db, const std::vector<std::filesystem::path>& roots, std::filesystem::path seenFile)
      : m_db(db), m_maxWatches(mostWatches()), m_seenFile(std::move(seenFile)) {
    m_seen = m_seenFile.empty() ? -1 : mtimeOf(m_seenFile);
    if (m_seen < 0) {
      m_seen = std::numeric_limits<std::int64_t>::max();
    }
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
    bool removed = false;
    for (const Root& root : m_roots) {
      const auto id = m_db.idOf(root.path);
      if (std::ranges::contains(root.opened ? roots.opened : roots.kept, std::filesystem::path(root.path))
          && (!root.opened || (id && m_watchOf.contains(static_cast<std::uint32_t>(*id))))) {
        continue;
      }
      const std::string below = join(root.path, "");
      std::erase_if(m_dirty, [&](const auto& item) {
        return item.second.path == root.path || item.second.path.starts_with(below);
      });
      m_db.removeTree(root.path);
      removed = true;
    }
    const bool firstWritten = commit();
    std::vector<std::filesystem::path> all = roots.kept;
    all.insert(all.end(), roots.opened.begin(), roots.opened.end());
    const bool rootsWritten = m_db.setRoots(all);
    m_wrote = true;
    m_missed = !rootsWritten || m_missed;
    const bool written = rootsWritten && firstWritten;
    if (removed && firstWritten) {
      dropLostWatches();
    }
    m_roots.clear();
    for (const std::filesystem::path& root : roots.kept) {
      addRoot(root, false);
    }
    for (const std::filesystem::path& root : roots.opened) {
      addRoot(root, true);
    }
    for (const Root& root : m_roots) {
      if (const auto id = m_db.idOf(root.path); id && !m_watchOf.contains(static_cast<std::uint32_t>(*id))) {
        watch(*id, openBelow(root.path, root.path, O_DIRECTORY), Keep::Always);
        markDirty(*id, root.path);
      }
    }
    if (followMounts()) {
      beginSweep(true);
    }
    return written;
  }

  bool LiveIndex::followMounts() {
    std::vector<InnerMount> now;
    for (const Root& root : m_roots) {
      if (!root.opened) {
        now.append_range(mountsBelow(root.path));
      }
    }
    std::ranges::sort(now);
    std::vector<InnerMount> changed;
    std::ranges::set_symmetric_difference(now, m_mounts, std::back_inserter(changed));
    m_mounts = std::move(now);
    for (InnerMount& mount : changed) {
      markAbove(mount.path);
      m_remounted.push_back(std::move(mount.path));
    }
    return !changed.empty();
  }

  const LiveIndex::Root* LiveIndex::rootOf(const std::string& path) const {
    const Root* best = nullptr;
    for (const Root& root : m_roots) {
      if (isBelow(path, root.path) && (best == nullptr || root.path.size() > best->path.size())) {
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
    followMounts();
    m_remounted.clear(); // no folder has a watch yet
    for (const Root& root : m_roots) {
      for (const char* name : {"", "Desktop", "Documents", "Downloads"}) {
        const std::string path = *name == '\0' ? root.path : join(root.path, name);
        if (const auto id = m_db.idOf(path)) {
          watch(*id, openBelow(root.path, path, O_DIRECTORY), Keep::Always);
          // Read once: which of its folders are skipped may have changed with this version.
          markDirty(*id, path);
        }
      }
    }
    return m_fd;
  }

  bool LiveIndex::mayWatch(Keep keep) const {
    const std::size_t most = keep == Keep::Recent ? m_maxWatches : m_maxWatches - m_maxWatches / 5;
    return keep == Keep::Always || (!m_watchesFull && m_byWatch.size() < most);
  }

  void LiveIndex::watch(std::int64_t id, const ipc::Fd& folder, Keep keep) {
    if (!folder || !mayWatch(keep)) {
      return;
    }
    const int wd = addWatch(m_fd, folder, kWatchMask | kWriteMask);
    if (wd < 0) {
      m_watchesFull = m_watchesFull || errno == ENOSPC;
      return;
    }
    const auto row = static_cast<std::uint32_t>(id);
    // inotify gives a renamed folder its old wd: the new row takes the watch, so unwatching the old row keeps it.
    if (const auto old = m_byWatch.find(wd); old != m_byWatch.end() && old->second != row) {
      m_watchOf.erase(old->second);
    }
    m_byWatch[wd] = row;
    m_watchOf[row] = wd;
  }

  void LiveIndex::unwatch(std::int64_t id) {
    if (const auto it = m_watchOf.find(static_cast<std::uint32_t>(id)); it != m_watchOf.end()) {
      inotify_rm_watch(m_fd, it->second);
      m_byWatch.erase(it->second);
      m_watchOf.erase(it);
    }
  }

  void LiveIndex::dropLostWatches() {
    std::erase_if(m_byWatch, [&](const auto& item) {
      if (m_db.entry(item.second)) {
        return false;
      }
      inotify_rm_watch(m_fd, item.first);
      m_watchOf.erase(item.second);
      return true;
    });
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
          beginSweep(true);
          // A file written in place does not change its folder's time, and flush() runs even on battery.
          for (const auto& [wd, id] : m_byWatch) {
            if (const std::string path = m_db.pathOf(id); !path.empty()) {
              markDirty(id, path);
            }
          }
          continue;
        }
        const auto it = m_byWatch.find(event->wd);
        if (it == m_byWatch.end()) {
          continue;
        }
        const std::uint32_t id = it->second;
        if ((event->mask & IN_IGNORED) != 0) {
          m_watchOf.erase(id);
          m_byWatch.erase(it);
          continue;
        }
        // A folder that moved or vanished is settled by rescanning its parent; its own events name it only.
        if ((event->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT)) != 0) {
          continue;
        }
        if ((event->mask & kWriteMask) != 0) {
          if (m_written.insert(id).second) {
            const std::string path = m_db.pathOf(id);
            if (const Root* root = rootOf(path)) {
              addWatch(m_fd, openBelow(root->path, path, O_DIRECTORY), kWatchMask);
            }
          }
          continue;
        }
        auto dirty = m_dirty.find({false, id});
        if (dirty == m_dirty.end()) {
          dirty = m_dirty.find({true, id});
        }
        if (dirty == m_dirty.end()) {
          const std::string path = m_db.pathOf(id);
          if (path.empty()) {
            continue; // its row went with the folder above it
          }
          dirty = markDirty(id, path);
        }
        if (event->len > 0 && (event->mask & (IN_DELETE | IN_MOVED_FROM | IN_ISDIR)) == 0) {
          dirty->second.written.emplace(event->name);
        }
      }
    }
  }

  LiveIndex::DirtyFolders::iterator LiveIndex::markDirty(std::int64_t id, const std::string& path, bool added) {
    const Root* root = rootOf(path);
    return m_dirty.try_emplace({root != nullptr && root->opened, id}, Dirty{.path = path, .added = added, .written = {}}).first;
  }

  void LiveIndex::markAbove(const std::string& path) {
    const Root* root = rootOf(path);
    for (std::string folder = path; root != nullptr && folder != root->path;) {
      folder.resize(std::max(folder.rfind('/'), std::size_t{1}));
      if (folder.size() < root->path.size()) {
        return;
      }
      if (stateOf(openBelow(root->path, folder, O_DIRECTORY)).kind == DiskState::Kind::Folder) {
        if (const auto id = m_db.idOf(folder)) {
          markDirty(*id, folder);
        }
        return;
      }
    }
  }

  bool LiveIndex::flush(std::chrono::milliseconds budget) {
    if (m_dirty.empty()) {
      return true;
    }
    const auto until = deadline(budget);
    std::vector<DirtyFolders::node_type> read;
    m_db.begin();
    while (!m_dirty.empty() && !m_db.failed() && (read.empty() || std::chrono::steady_clock::now() < until)) {
      read.push_back(m_dirty.extract(m_dirty.begin()));
      rescan(read.back().key().second, read.back().mapped());
    }
    m_writeFailed = !commit();
    if (m_writeFailed) {
      for (auto& folder : read) {
        m_dirty.insert(std::move(folder));
      }
    }
    return m_dirty.empty();
  }

  bool LiveIndex::commit() {
    m_wrote = true;
    const bool ok = m_db.commit();
    m_missed = !ok || m_missed;
    return ok;
  }

  void LiveIndex::sweep() {
    m_sweep = SweepState::Idle;
    m_files.clear();
    m_fileNext = 0;
    m_filesEnd.clear();
    beginSweep(true);
    while (!sweepSlice(std::chrono::milliseconds::max())) {
    }
    flush();
  }

  void LiveIndex::beginSweep(bool everyFile) {
    if (m_sweep != SweepState::Idle) {
      m_sweepAgain = m_sweepAgain || everyFile;
      return;
    }
    followMounts();
    m_rewatch = std::exchange(m_remounted, {});
    m_everyFile = std::exchange(m_missed, false) || everyFile || !m_rewatch.empty();
    m_watchesFull = false;
    m_unwatched = false;
    m_compare = std::exchange(m_written, {});
    // A folder still waiting may hold a change that only its event tells.
    m_sweepSeen = m_everyFile || m_dirty.empty() ? realTime() - kSeenMargin : 0;
    m_sweep = SweepState::Begun;
  }

  bool LiveIndex::sweepSlice(std::chrono::milliseconds budget) {
    const auto until = deadline(budget);
    switch (m_sweep) {
      case SweepState::Idle:
        return true;
      case SweepState::Begun:
        m_sweepFolders = m_db.folders();
        // The folders inside one that was moved away keep theirs.
        if (m_byWatch.size() > m_sweepFolders.size()) {
          dropLostWatches();
        }
        std::ranges::sort(m_sweepFolders, std::ranges::greater{}, &Folder::mtime);
        m_sweepNext = 0;
        m_sweep = SweepState::Folders;
        return false;
      case SweepState::Folders:
        if (!sweepFolders(until)) {
          return false;
        }
        m_sweepNext = 0;
        if (m_everyFile || m_unwatched || !m_compare.empty()) {
          m_sweep = SweepState::Files;
        } else {
          endSweep();
        }
        return m_sweep == SweepState::Idle;
      case SweepState::Files:
        if (sweepFiles(until)) {
          endSweep();
        }
        return m_sweep == SweepState::Idle;
    }
    return true;
  }

  // Each folder is watched before it is compared, so a change after the comparison comes as an event.
  bool LiveIndex::sweepFolders(std::chrono::steady_clock::time_point until) {
    // The clock is read for each folder: on a busy disk one cold read can take longer than the budget.
    for (bool any = false; m_sweepNext < m_sweepFolders.size(); ++m_sweepNext, any = true) {
      if (any && std::chrono::steady_clock::now() >= until) {
        return false;
      }
      const Folder& folder = m_sweepFolders[m_sweepNext];
      const Root* root = rootOf(folder.path);
      const bool remounted = std::ranges::any_of(m_rewatch, [&](const std::string& path) { return isBelow(folder.path, path); });
      if (remounted) {
        unwatch(folder.id);
      }
      const bool watched = m_watchOf.contains(static_cast<std::uint32_t>(folder.id));
      // Every change on an opened drive comes from this computer; a look could wake it.
      if (root == nullptr || (root->opened && watched)) {
        continue;
      }
      const ipc::Fd open = openBelow(root->path, folder.path, O_DIRECTORY);
      DiskState now = stateOf(open);
      if (now.kind == DiskState::Kind::Covered) {
        continue;
      }
      // A flush between slices may have removed this folder.
      if (open && (!watched || m_compare.contains(static_cast<std::uint32_t>(folder.id))) && m_db.entry(folder.id)) {
        watch(folder.id, open, watched ? Keep::Always : folder.mtime >= recentSince() ? Keep::Recent : Keep::Old);
        now = stateOf(open);
        m_unwatched = m_unwatched || !m_watchOf.contains(static_cast<std::uint32_t>(folder.id));
      }
      if ((remounted || now.kind == DiskState::Kind::None || now.mtime != folder.mtime) && m_db.entry(folder.id)) {
        markDirty(folder.id, folder.path);
      }
    }
    return true;
  }

  bool LiveIndex::sweepFiles(std::chrono::steady_clock::time_point until) {
    std::vector<Change> changes;
    auto spent = [&, any = false]() mutable { return std::exchange(any, true) && std::chrono::steady_clock::now() >= until; };
    for (; m_sweepNext < m_sweepFolders.size(); ++m_sweepNext, m_files.clear(), m_fileNext = 0, m_filesEnd.clear()) {
      const Folder& folder = m_sweepFolders[m_sweepNext];
      const auto row = static_cast<std::uint32_t>(folder.id);
      if (!m_everyFile && m_watchOf.contains(row) && !m_compare.contains(row)) {
        continue;
      }
      const Root* root = rootOf(folder.path);
      if (root == nullptr || root->opened) {
        continue;
      }
      if (spent()) {
        apply(changes);
        return false;
      }
      const ipc::Fd open = openBelow(root->path, folder.path, O_DIRECTORY);
      while (open) {
        if (m_fileNext == m_files.size()) {
          m_files = m_db.files(folder.id, m_filesEnd, kFilesAtOnce);
          m_fileNext = 0;
          if (m_files.empty()) {
            break;
          }
          m_filesEnd = m_files.back().name;
        }
        if (spent()) {
          apply(changes);
          return false;
        }
        Child& file = m_files[m_fileNext++];
        const DiskState now = stateIn(open, file.name);
        if (now.kind != DiskState::Kind::File) {
          markDirty(folder.id, folder.path);
        } else if (changed(file, now)) {
          changes.push_back({.file = std::move(file), .now = now});
        }
      }
    }
    apply(changes);
    return true;
  }

  void LiveIndex::postponeFiles() {
    m_missed = m_missed || m_everyFile || !m_compare.empty();
    m_sweepSeen = 0;
    endSweep();
  }

  void LiveIndex::endSweep() {
    std::vector<Folder>().swap(m_sweepFolders); // `= {}` keeps the capacity
    std::vector<Child>().swap(m_files);
    m_fileNext = 0;
    m_filesEnd.clear();
    shrink(m_byWatch);
    shrink(m_watchOf);
    m_sweep = SweepState::Idle;
    if (m_sweepSeen != 0 && !m_missed && !m_sweepAgain) {
      m_seen = m_sweepSeen;
      if (m_wrote && !m_seenFile.empty()) {
        const ipc::Fd file(open(m_seenFile.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600));
        const timespec at{.tv_sec = m_seen / kNanosPerSecond, .tv_nsec = m_seen % kNanosPerSecond};
        const std::array<timespec, 2> times{at, at};
        m_wrote = !file || futimens(file.get(), times.data()) != 0;
      }
    }
    if (std::exchange(m_sweepAgain, false)) {
      beginSweep(true);
    }
  }

  bool LiveIndex::changed(const Child& file, const DiskState& now) const {
    // A changed text with the old time and size shows in the time of the last change to the inode.
    return now.mtime != file.mtime || now.size != file.size
        || (now.ctime > m_seen && now.ctime != now.mtime && extractable(file.name));
  }

  void LiveIndex::apply(const Change& change) {
    m_db.update(change.file.id, change.now.mtime, change.now.size);
    if (change.file.mtime == change.now.mtime) {
      m_db.readAgain(change.file.id);
    }
  }

  void LiveIndex::apply(const std::vector<Change>& changes) {
    if (changes.empty()) {
      return;
    }
    m_db.begin();
    for (const Change& change : changes) {
      apply(change);
    }
    commit();
  }

  std::optional<DiskState> LiveIndex::look(const std::string& path) const {
    const Root* root = rootOf(path);
    if (root != nullptr && root->opened) {
      return std::nullopt;
    }
    return root == nullptr ? DiskState{} : stateOf(openBelow(root->path, path));
  }

  std::optional<ipc::Fd> LiveIndex::openFolder(const std::string& path) const {
    const Root* root = rootOf(path);
    if (root != nullptr && root->opened) {
      return std::nullopt;
    }
    return root == nullptr ? ipc::Fd() : openBelow(root->path, path, O_DIRECTORY);
  }

  std::vector<std::int64_t> LiveIndex::recheck(const std::vector<std::string>& paths) {
    std::vector<Change> changes;
    std::unordered_set<std::string> above; // the folders whose missing entries are dealt with
    for (const std::string& path : paths) {
      const auto id = m_db.idOf(path);
      const auto row = id ? m_db.entry(*id) : std::nullopt;
      const auto now = look(path);
      if (!row || !now || now->kind == DiskState::Kind::Covered) {
        continue;
      }
      if (now->kind != (row->isDir ? DiskState::Kind::Folder : DiskState::Kind::File)) {
        if (above.insert(path.substr(0, path.rfind('/'))).second) {
          markAbove(path);
        }
      } else if (row->isDir) {
        markDirty(*id, path);
      } else if (changed(*row, *now)) {
        changes.push_back({.file = *row, .now = *now});
      }
    }
    apply(changes);
    std::vector<std::int64_t> files;
    for (const Change& change : changes) {
      files.push_back(change.file.id);
    }
    return files;
  }

  void LiveIndex::rescan(std::int64_t id, const Dirty& folder) {
    const std::string& path = folder.path;
    const Root* root = rootOf(path);
    // Its row may have gone with the folder above it since it was marked.
    if (root == nullptr || m_db.idOf(path) != id) {
      return;
    }
    const bool isRoot = path == root->path;
    // Its time from before its entries are read: a change while they are read then differs from it.
    const DiskState before = stateOf(openBelow(root->path, path, O_DIRECTORY));
    if (before.kind == DiskState::Kind::Covered) {
      return;
    }
    std::vector<DiskEntry> entries;
    const FolderRead read =
        before.kind == DiskState::Kind::None ? FolderRead::Missing : readFolder(path, isRoot, root->device, entries);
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
        const Child& child = it->second;
        if (!entry.isDir
            && (child.mtime != entry.mtime || child.size != entry.size
                || (entry.ctime != entry.mtime && folder.written.contains(entry.name)))) {
          apply({.file = child,
                 .now = {.kind = DiskState::Kind::File, .mtime = entry.mtime, .size = entry.size, .ctime = entry.ctime}});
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
        // Watched before it is read, so no change is lost.
        watch(childId, openBelow(root->path, childPath, O_DIRECTORY), Keep::Recent);
        markDirty(childId, childPath, true);
      } else if (root->opened && extractable(entry.name)) {
        m_db.keepNameOnly(childId);
      }
    }
    for (const auto& [name, child] : known) {
      if (child.isDir) {
        // Its files are back when the other file system goes; until then no answer shows them.
        if (read != FolderRead::Skipped
            && stateOf(openBelow(root->path, join(path, name))).kind == DiskState::Kind::Covered) {
          continue;
        }
        unwatch(child.id);
      }
      m_db.removeTree(child.id);
    }
    // The folder's own time is recorded after its rows match the disk, so sweep() sees it as settled.
    m_db.update(id, before.mtime, 0);
    // An unpacked tree of old folders leaves the last watches to folders in use.
    if (folder.added && before.mtime < recentSince() && !mayWatch(Keep::Old)) {
      unwatch(id);
    }
  }

} // namespace andromeda::index
