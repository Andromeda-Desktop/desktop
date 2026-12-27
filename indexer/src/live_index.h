#pragma once

#include "index_db.h"
#include "roots.h"

#include <sys/types.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace andromeda::index {

  // Keeps an index current. inotify watches the folders changed in the last kRecentDays plus each root and its
  // Desktop, Documents and Downloads; sweep() finds changes in every other folder by comparing folder times.
  // Events only mark a folder dirty; flush() rescans dirty folders against their rows.
  class LiveIndex {
  public:
    static constexpr int kRecentDays = 30;

    LiveIndex(IndexDb& db, const std::vector<std::filesystem::path>& roots);
    ~LiveIndex();
    LiveIndex(const LiveIndex&) = delete;
    LiveIndex& operator=(const LiveIndex&) = delete;

    // Sets the watches; returns the inotify fd to poll, or -1.
    int start();
    // Follows drives that were mounted or unmounted, after start(). A new root is filled by flush(). An opened drive is
    // found by name only: reading its files for their text would keep it busy, and a busy drive cannot be ejected.
    // False when that could not be written: call it again later.
    bool setRoots(const SearchRoots& roots);
    // Reads pending inotify events (non-blocking) and marks their folders dirty.
    void readEvents();
    // Rescans dirty folders, those on opened drives last, until none is left (true) or the budget is spent.
    bool flush(std::chrono::milliseconds budget = std::chrono::milliseconds::max());
    // The last flush() could not write to the index: its folders are still dirty, and it is worth a pause.
    [[nodiscard]] bool writeFailed() const { return m_writeFailed; }
    // What flush() would read next is on an opened drive.
    [[nodiscard]] bool readsOpenedDrive() const { return !m_dirty.empty() && m_dirty.begin()->first.first; }
    // Rescans every indexed folder whose time on disk differs from the index (the fallback for unwatched folders
    // and for a full event queue).
    void sweep();
    // The same sweep in slices, so queries are answered between them: beginSweep moves Idle to Running (no-op when
    // Running); sweepSlice marks changed folders dirty for up to budget and returns true when the sweep is done.
    // A file written in place leaves its folder's time as it was, so each sweep also marks the unwatched ones among
    // the next `reread` folders dirty, wherever the last one stopped; opened drives are left alone.
    void beginSweep(std::size_t reread = 0);
    bool sweepSlice(std::chrono::milliseconds budget);
    [[nodiscard]] bool sweeping() const { return m_sweep == SweepState::Running; }
    [[nodiscard]] bool dirty() const { return !m_dirty.empty(); }
    [[nodiscard]] std::size_t watchCount() const { return m_byWatch.size(); }

  private:
    struct Watched {
      std::int64_t id;
      std::string path;
    };

    void watch(std::int64_t id, const std::string& path);
    void unwatch(std::int64_t id);
    struct Root {
      std::string path;
      dev_t device = 0;
      bool opened = false;
    };
    // `added`: seen for the first time, so it keeps its watch only when it changed lately.
    struct Dirty {
      std::string path;
      bool added = false;
    };
    void addRoot(const std::filesystem::path& path, bool opened);
    void markDirty(std::int64_t id, const std::string& path, bool added = false);
    void markChanged();
    // The longest root that holds path.
    [[nodiscard]] const Root* rootOf(const std::string& path) const;
    // The running sweep reads the folder at this position again whatever its time says.
    [[nodiscard]] bool rereads(std::size_t position) const;
    void rescan(std::int64_t id, const Dirty& folder);

    IndexDb& m_db;
    std::vector<Root> m_roots;
    int m_fd = -1;
    std::unordered_map<int, Watched> m_byWatch;
    std::unordered_map<std::int64_t, int> m_watchOf;
    std::map<std::pair<bool, std::int64_t>, Dirty> m_dirty; // by "on an opened drive", then folder id
    enum class SweepState : std::uint8_t { Idle, Running };
    SweepState m_sweep = SweepState::Idle;
    std::vector<Folder> m_sweepFolders; // Running: the folders at beginSweep; m_sweepNext is the next to compare
    std::size_t m_sweepNext = 0;
    std::size_t m_rereadFrom; // the folders at [m_rereadFrom, m_rereadEnd) are read again by this sweep
    std::size_t m_rereadEnd = 0;
    bool m_writeFailed = false;
  };

} // namespace andromeda::index
