#pragma once

#include "core/files/directory_watcher.h"
#include "core/files/file_info.h"
#include "core/timer_manager.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

enum class FileSortKey : std::uint8_t { Name, Size, Modified, Kind, Added };

struct FileSort {
  FileSortKey key = FileSortKey::Name;
  bool descending = false;
  bool foldersFirst = true;
};

// The entries of one directory, listed off the main thread and kept current by inotify. The listing has two phases:
// names first (Ready, entries may have pendingStat), then stat on worker threads, rows asked by prioritizeStat first. One model per directory
// per process (FileModel::open), shared by every window and the picker; views keep their own sort and filter
// through FileModelView.
class FileModel : public std::enable_shared_from_this<FileModel> {
public:
  enum class Status : std::uint8_t { Loading, Ready, Missing, Denied, Error };

  struct Change {
    enum class Type : std::uint8_t { Reset, Inserted, Removed, Updated, Renamed };
    Type type = Type::Reset;
    std::string name;    // Inserted, Removed, Updated, Renamed (old name); empty Updated = a batch of stat results
    std::string newName; // Renamed
    std::vector<std::string> modified; // a batch: names that were there before and changed (their previews are stale)
    // A stat batch: only these entries() indices got a new pointer; names, count and order are unchanged.
    bool statOnly = false;
    std::vector<std::size_t> statted;
  };
  using Listener = std::function<void(const Change& change)>;

  // The shared model for dir (lexically normalised). The watcher must outlive every model.
  [[nodiscard]] static std::shared_ptr<FileModel> open(const std::filesystem::path& dir, DirectoryWatcher& watcher);
  ~FileModel();

  FileModel(const FileModel&) = delete;
  FileModel& operator=(const FileModel&) = delete;

  [[nodiscard]] const std::filesystem::path& directory() const noexcept { return m_dir; }
  [[nodiscard]] Status status() const noexcept { return m_status; }
  // False when the folder could not be watched (the inotify watch limit, a file system without it): no live updates.
  [[nodiscard]] bool live() const noexcept { return m_watch >= 0; }
  [[nodiscard]] const std::string& error() const noexcept { return m_error; }
  // In name order (collateKey, then name bytes). An update replaces the pointer, so a view's old row stays valid until
  // it rebuilds.
  [[nodiscard]] const std::vector<std::shared_ptr<const FileInfo>>& entries() const noexcept { return m_entries; }
  [[nodiscard]] const FileInfo* find(std::string_view name) const;

  // Returns a token; the listener stays while the token lives.
  [[nodiscard]] std::shared_ptr<void> subscribe(Listener listener);
  // Lists the directory again (after a watch overflow, or on F5).
  void reload();
  // True from reload() until its listing lands; the status and entries stay the previous listing's meanwhile.
  [[nodiscard]] bool relisting() const noexcept { return m_listing; }
  // A big listing stats only the rows asked for here (the visible ones); replaces the previous request.
  void prioritizeStat(std::span<const std::shared_ptr<const FileInfo>> rows);
  // While a returned token lives, every entry gets its stat (a size or date sort or group, a gallery, the desktop).
  [[nodiscard]] std::shared_ptr<void> needAllStats();
  // True until every entry of the current listing has its stat fields.
  [[nodiscard]] bool statPending() const noexcept { return m_statJob != nullptr; }

private:
  struct StatJob;
  friend struct StatJob;

  FileModel(std::filesystem::path dir, DirectoryWatcher& watcher);
  void applyStats(StatJob& job);
  void updateStatWalk();
  void insertSorted(std::shared_ptr<const FileInfo> info);
  void startWatch();
  void onWatch(DirectoryWatcher::Event event, const std::string& name, const std::string& newName);
  // Applies every name in m_pending in one merge and one notify (an untar of 10k files is one rebuild, not 10k).
  void flushWatch();
  void notify(const Change& change);

  std::filesystem::path m_dir;
  DirectoryWatcher& m_watcher;
  DirectoryWatcher::WatchId m_watch = -1;
  Status m_status = Status::Loading;
  std::string m_error;
  std::vector<std::shared_ptr<const FileInfo>> m_entries;
  std::vector<std::weak_ptr<Listener>> m_listeners;
  std::uint64_t m_generation = 0; // a listing result for an older reload() is dropped
  bool m_listing = false;
  std::set<std::string> m_pending; // names a watch event touched; held while a listing runs, applied on its result
  Timer m_flush;
  std::shared_ptr<StatJob> m_statJob;
  std::size_t m_allStatsWanted = 0; // live needAllStats() tokens
};

// A sorted, filtered row list over a FileModel, for one view.
class FileModelView {
public:
  explicit FileModelView(std::shared_ptr<FileModel> model);
  // Start a view at its final settings before its first rebuild or callback.
  FileModelView(std::shared_ptr<FileModel> model, FileSort sort, bool showHidden);
  ~FileModelView();
  FileModelView(const FileModelView&) = delete;
  FileModelView& operator=(const FileModelView&) = delete;

  void setSort(FileSort sort);
  void setShowHidden(bool show);
  // Per-view exceptions are exact directory entry names, never display labels or saved preferences.
  void setRevealedHidden(std::set<std::string> names);
  [[nodiscard]] const std::set<std::string>& revealedHidden() const noexcept { return m_revealedHidden; }
  // Case-insensitive substring on the display name; empty shows all.
  void setFilter(std::string text);
  // Extra row test (picker file-type filters); null shows all.
  void setPredicate(std::function<bool(const FileInfo&)> predicate);
  // Called after the rows changed (any model change or setting).
  void setChangedCallback(std::function<void()> callback) { m_onChanged = std::move(callback); }
  // When set, a stat batch that keeps the row order replaces rows in place and reports their indices here instead of
  // calling the changed callback.
  void setRowsPatchedCallback(std::function<void(std::span<const std::size_t>)> callback) {
    m_onPatched = std::move(callback);
  }

  [[nodiscard]] const std::vector<std::shared_ptr<const FileInfo>>& rows() const noexcept { return m_rows; }
  [[nodiscard]] FileModel& model() noexcept { return *m_model; }
  [[nodiscard]] const FileSort& sort() const noexcept { return m_sort; }

  // True when a should come before b under sort (exposed for tests and the column view).
  [[nodiscard]] static bool before(const FileInfo& a, const FileInfo& b, const FileSort& sort);

private:
  void rebuild();
  bool patch(const FileModel::Change& change);

  std::shared_ptr<FileModel> m_model;
  std::shared_ptr<void> m_subscription;
  FileSort m_sort;
  bool m_showHidden = false;
  std::set<std::string> m_revealedHidden;
  std::string m_filter;
  std::function<bool(const FileInfo&)> m_predicate;
  std::vector<std::shared_ptr<const FileInfo>> m_rows;
  std::vector<std::uint32_t> m_rowOf; // entries() index -> m_rows index, kNoRow when filtered out
  std::vector<std::size_t> m_patched;
  std::function<void()> m_onChanged;
  std::function<void(std::span<const std::size_t>)> m_onPatched;
  std::shared_ptr<void> m_allStats; // held under a size or date sort
};
