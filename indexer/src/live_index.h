#pragma once

#include "folder_reader.h"
#include "index_db.h"
#include "roots.h"

#include <sys/types.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <flat_map>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace andromeda::index {

  // Keeps an index current. inotify watches each root and its Desktop, Documents and Downloads from the start, and the
  // other folders as the first sweep comes to them, those changed last first, up to kMaxWatches. A sweep compares the
  // time of every folder, and the files of those without a watch or with a file that was written: a program that keeps
  // it open sends no other event. The first sweep, and one after lost events, compares the files of all. Events only
  // mark a folder dirty; flush() rescans dirty folders against their rows.
  class LiveIndex {
  public:
    static constexpr int kRecentDays = 30;

    // seenFile: its time says up to when all changes on disk are in the index, for the next run; empty = not kept.
    LiveIndex(IndexDb& db, const std::vector<std::filesystem::path>& roots, std::filesystem::path seenFile = {});
    ~LiveIndex();
    LiveIndex(const LiveIndex&) = delete;
    LiveIndex& operator=(const LiveIndex&) = delete;

    // Sets the first watches; returns the inotify fd to poll, or -1.
    int start();
    // Follows mounts and unmounts, after start(). A new root is filled by flush(), and a folder that was mounted inside a
    // root by a sweep. An opened drive is found by name only: reading its files for their text would keep it busy, and a
    // busy drive cannot be ejected. False when that could not be written: call it again later.
    bool setRoots(const SearchRoots& roots);
    // Reads pending inotify events (non-blocking) and marks their folders dirty.
    void readEvents();
    // Rescans dirty folders, those on opened drives last, until none is left (true) or the budget is spent.
    bool flush(std::chrono::milliseconds budget = std::chrono::milliseconds::max());
    // The last flush() could not write to the index: its folders are still dirty, and it is worth a pause.
    [[nodiscard]] bool writeFailed() const { return m_writeFailed; }
    // What flush() would read next is on an opened drive.
    [[nodiscard]] bool readsOpenedDrive() const { return !m_dirty.empty() && m_dirty.begin()->first.first; }

    // Compares everything with the disk and applies what changed.
    void sweep();
    // The same in slices, so queries are answered between them: beginSweep moves Idle to Folders; while a sweep runs,
    // everyFile makes another one follow it. sweepSlice works for up to budget and returns true when the sweep is done.
    void beginSweep(bool everyFile);
    bool sweepSlice(std::chrono::milliseconds budget);
    [[nodiscard]] bool sweeping() const { return m_sweep != SweepState::Idle; }
    [[nodiscard]] bool comparingFiles() const { return m_sweep == SweepState::Files; }
    // Ends a sweep that compares files; the next one compares those of every folder.
    void postponeFiles();

    // What is at an indexed path now, or nullopt for one on an opened drive: a look could wake the drive or keep it from
    // being ejected, and its folders are watched.
    [[nodiscard]] std::optional<DiskState> look(const std::string& path) const;
    // The folder to look at its files with stateIn(), or nullopt as above.
    [[nodiscard]] std::optional<ipc::Fd> openFolder(const std::string& path) const;
    // Applies what a look found at these paths: files get their present time and size at once, and the rest marks its
    // folder dirty. Returns the files that changed.
    std::vector<std::int64_t> recheck(const std::vector<std::string>& paths);

    [[nodiscard]] bool dirty() const { return !m_dirty.empty(); }
    [[nodiscard]] std::size_t watchCount() const { return m_byWatch.size(); }

  private:
    struct Root {
      std::string path;
      dev_t device = 0;
      bool opened = false;
    };
    struct Dirty {
      std::string path;
      bool added = false; // seen for the first time
      std::set<std::string, std::less<>> written; // files an event named: their text may have changed at the same time and size
    };
    struct Change {
      Child file;
      DiskState now;
    };
    using DirtyFolders = std::map<std::pair<bool, std::int64_t>, Dirty>; // by "on an opened drive", then folder id
    enum class Keep : std::uint8_t { Always, Recent, Old }; // which folders get the last watches
    enum class SweepState : std::uint8_t {
      Idle,
      Begun,
      Folders, // m_sweepNext is the next folder to watch and compare the time of
      Files,   // m_sweepNext is the folder whose files are compared, m_files a part of them, up to m_filesEnd
    };

    void addRoot(const std::filesystem::path& path, bool opened);
    // Compares the mounts inside the roots with m_mounts; true when some came or went.
    bool followMounts();
    // The longest root that holds path.
    [[nodiscard]] const Root* rootOf(const std::string& path) const;
    [[nodiscard]] bool mayWatch(Keep keep) const;
    void watch(std::int64_t id, const ipc::Fd& folder, Keep keep);
    void unwatch(std::int64_t id);
    void dropLostWatches(); // those of folders that left the index
    DirtyFolders::iterator markDirty(std::int64_t id, const std::string& path, bool added = false);
    // Marks the nearest folder above path that is still there.
    void markAbove(const std::string& path);
    void rescan(std::int64_t id, const Dirty& folder);
    bool sweepFolders(std::chrono::steady_clock::time_point until);
    bool sweepFiles(std::chrono::steady_clock::time_point until);
    void endSweep();
    [[nodiscard]] bool changed(const Child& file, const DiskState& now) const;
    void apply(const Change& change);
    void apply(const std::vector<Change>& changes);
    bool commit();

    IndexDb& m_db;
    std::vector<Root> m_roots;
    int m_fd = -1;
    std::size_t m_maxWatches = 0;
    bool m_watchesFull = false; // the kernel refused one since the last sweep began
    std::flat_map<int, std::uint32_t> m_byWatch; // folder id by watch; flat: a tenth of the memory of nodes with paths
    std::flat_map<std::uint32_t, int> m_watchOf;
    DirtyFolders m_dirty;
    std::vector<InnerMount> m_mounts;
    std::vector<std::string> m_remounted; // where one came or went: the watches below are on folders no longer seen there
    std::vector<std::string> m_rewatch;   // those the sweep that runs watches and reads again
    std::set<std::uint32_t> m_written; // folders with a file written since the last sweep, closed or not
    std::set<std::uint32_t> m_compare; // those the sweep that runs has to compare the files of

    SweepState m_sweep = SweepState::Idle;
    bool m_everyFile = false;  // this sweep compares the files of watched folders too
    bool m_sweepAgain = false; // events were lost while this sweep ran
    bool m_unwatched = false;  // this sweep came to a folder that got no watch
    bool m_missed = false;    // a change may have been lost: the next sweep compares every file
    std::vector<Folder> m_sweepFolders;
    std::size_t m_sweepNext = 0;
    std::vector<Child> m_files;
    std::size_t m_fileNext = 0;
    std::string m_filesEnd;

    std::filesystem::path m_seenFile;
    std::int64_t m_seen;             // changes on disk up to this time are in the index
    std::int64_t m_sweepSeen = 0;    // what m_seen becomes when this sweep ends well; 0 = it stays
    bool m_wrote = true;             // the index changed since m_seenFile was written
    bool m_writeFailed = false;
  };

} // namespace andromeda::index
