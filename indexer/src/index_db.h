#pragma once

#include "file_kind.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace andromeda::index {

  struct FileRow {
    std::string path;
    std::string name;
    std::int64_t mtime = 0; // nanoseconds since the epoch
    std::int64_t size = 0;
    EntryType type = EntryType::File;
  };

  struct Child {
    std::int64_t id = 0;
    std::string name;
    std::int64_t mtime = 0;
    std::int64_t size = 0;
    bool isDir = false;
  };

  struct ContentTask {
    std::int64_t id = 0;
    std::int64_t mtime = 0;
    std::string path;
  };

  // Part of the answer of IndexDb::filesOf.
  struct FilePage {
    std::vector<FileRow> rows;
    std::int64_t next = 0; // the id to ask on from; 0: that was all
  };

  struct Folder {
    std::int64_t id = 0;
    std::string path;
    std::int64_t mtime = 0;
  };

  // The file holds an index of this version whose first root is `home`; otherwise it must be built again. Other roots
  // come and go with setRoots().
  [[nodiscard]] bool indexIsCurrent(const std::filesystem::path& file, const std::filesystem::path& home);

  // The file index: one SQLite database in WAL mode. Files form a tree (parent id + name, roots have parent 0 and
  // their absolute path as name), so no full path is stored. Name search scans an in-memory copy of all names
  // (about 50 B per entry): SQLite FTS5 costs about 1 us per match, too slow for 3-letter queries.
  class IndexDb {
  public:
    // bulk: a fresh file built by one crawl; no journal until finishBulk(), so a crash leaves only a temp file.
    explicit IndexDb(const std::filesystem::path& file, bool bulk = false);
    ~IndexDb();
    IndexDb(const IndexDb&) = delete;
    IndexDb& operator=(const IndexDb&) = delete;

    [[nodiscard]] bool ok() const { return m_db != nullptr; }
    // SQLite found the file malformed: only building it again helps. A full disk or a lock is not that.
    [[nodiscard]] bool damaged() const { return m_damaged; }

    void begin();
    // Keeps all writes since begin(), or none of them (false) when one failed (a full disk, another connection that
    // held the file too long); the index is then as it was before begin().
    bool commit();
    // commit() will return false.
    [[nodiscard]] bool failed() const { return m_failed; }
    // Inserts a row with a known id into a bulk database.
    void insert(std::int64_t id, std::int64_t parent, std::string_view name, std::int64_t mtime, std::int64_t size,
                EntryType type);
    // Ends a bulk build: switches the file to WAL for normal use. False when a row was not written.
    bool finishBulk();
    // Live updates: add a new entry and return its id; change size and time of an entry.
    std::int64_t add(std::int64_t parent, std::string_view name, std::int64_t mtime, std::int64_t size, EntryType type);
    void update(std::int64_t id, std::int64_t mtime, std::int64_t size);
    // Drops the roots not in the list with all below them, and adds the new ones empty: the next sweep fills them.
    // False when nothing was changed.
    bool setRoots(const std::vector<std::filesystem::path>& roots);
    [[nodiscard]] bool hasChildren(std::int64_t id) const;
    // Makes a folder a Repo or a plain Folder again.
    void setType(std::int64_t id, EntryType type);
    [[nodiscard]] std::vector<FileRow> newestFiles(std::string_view folder, int limit) const;
    [[nodiscard]] std::vector<Child> children(std::int64_t parent) const;
    // At most `limit` files of a folder by name, from the one behind `after`.
    [[nodiscard]] std::vector<Child> files(std::int64_t folder, std::string_view after, int limit) const;
    [[nodiscard]] std::optional<Child> entry(std::int64_t id) const;
    // Absolute path of an entry; empty when it is gone.
    [[nodiscard]] std::string pathOf(std::int64_t id) const;
    // Every indexed folder with its absolute path, roots first.
    [[nodiscard]] std::vector<Folder> folders() const;
    // Removes an entry and everything below it.
    void removeTree(std::int64_t id);
    // Id of an absolute path, or nullopt when it is not indexed.
    [[nodiscard]] std::optional<std::int64_t> idOf(std::string_view path) const;
    // Removes path and everything below it.
    void removeTree(std::string_view path);

    // Name search, without case or accents (foldName): exact name first, then name prefix, then substring; within each
    // group entries of the first root (home) first, then newer files first. Queries need 3 characters, or 1 with a kind; shorter ones return nothing. With a kind
    // and no text: the newest entries of that kind. The first query loads the names into memory; loadNames() does it
    // ahead of time. Writes by insert() after the load are not seen.
    // After the substring hits come names that hold some words of text while the folders above them hold the rest. Each
    // of these groups lists files inside a repository after all other files, but an exact name there comes before the
    // substring hits. Letters in order and typos are tried only
    // when nothing else matched. With `under` (an indexed folder) only entries below it count.
    [[nodiscard]] std::vector<FileRow> queryNames(std::string_view text, int limit, FileKind kind = FileKind::Any,
                                                  std::optional<std::int64_t> under = std::nullopt) const;
    void loadNames() const;
    [[nodiscard]] std::int64_t count() const;

    // Every file of a kind that is the user's own, in pages of about maxBytes of paths, by id from the one behind
    // `after`. Left out: empty files, and all below a repository or a folder of a program or a project
    // (programFile, programFolder). A folder set with setOwnFolders() is never one of a program.
    [[nodiscard]] FilePage filesOf(FileKind kind, std::int64_t after, std::size_t maxBytes) const;
    // Folders where the user drops anything, such as Downloads: one library in them says nothing about the rest.
    void setOwnFolders(std::vector<std::string> folders);
    // Another number whenever filesOf(kind) may have another answer, and in each run of the program.
    [[nodiscard]] std::uint64_t changes(FileKind kind) const { return m_changes.at(static_cast<std::size_t>(kind)); }

    // Content index (FTS5, unicode61 without diacritics): words in file text, prefix match on the last word.
    // Files whose text is missing or older than the file, extractable by name and at most kMaxContentFile bytes;
    // newest first, at most limit, only files changed at or after minMtime (nanoseconds), from the one behind `after`.
    [[nodiscard]] std::vector<ContentTask> contentTasks(std::int64_t limit, std::int64_t minMtime = 0,
                                                        const ContentTask* after = nullptr) const;
    // Lists files contentTasks() does not know: those of an index from before the list, and those a new version can
    // read. Compares the next `ids` ids in one short transaction; true while more are left.
    static constexpr int kListedAtOnce = 4000;
    bool completeContentTasks(int ids = kListedAtOnce);
    // True while the file is one of contentTasks() with this mtime.
    [[nodiscard]] bool needsContent(std::int64_t id, std::int64_t mtime) const;
    // The task for one file, if it is one of contentTasks().
    [[nodiscard]] std::optional<ContentTask> contentTask(std::int64_t id) const;
    // Makes a file one of contentTasks() again although its time is the one its text was read at. Until then its text
    // does not match.
    void readAgain(std::int64_t id);
    // Keeps the text of a file out of the index: it is found by name only.
    void keepNameOnly(std::int64_t id);
    // Marks a file as being read before extraction starts, so one that takes this program down is skipped in the end.
    void markExtracting(std::int64_t id, std::int64_t mtime);
    // Replaces the text of a file; nullopt records a file that could not be read. False when that could not be written:
    // the file is still to be read.
    bool storeContent(std::int64_t id, std::int64_t mtime, const std::optional<std::string>& text);
    // Files this program left marked as being read, by a crash or because it was stopped, are read once more; a file
    // left marked for the second time is recorded as unreadable.
    void failInterrupted();
    // Gives back the names and the page cache of this connection; the next search loads the names again.
    void releaseMemory();
    // Files whose text holds every word of text, best match first, files inside repositories after all others; skips
    // the paths in excludePaths, and files that changed since their text was read. With `under` (an indexed folder) only
    // files below it.
    [[nodiscard]] std::vector<FileRow> queryContent(std::string_view text, int limit,
                                                    const std::vector<std::string>& excludePaths = {},
                                                    std::optional<std::int64_t> under = std::nullopt) const;
    // True when the text of the file at this absolute path is in the content index.
    [[nodiscard]] bool hasContent(std::string_view path) const;
    static constexpr std::int64_t kMaxContentFile = 50LL * 1024 * 1024;

  private:
    // Entries sorted by id (add() gives no id twice), so offsets grow too. Ids fit 32
    // bits, as each id is one more than the largest so far.
    struct NameEntry {
      std::uint32_t id;
      std::uint32_t mtime;  // seconds, for ranking only
      std::uint32_t parent; // position of the folder that holds it, always an earlier one; a root holds its own
      FileKind kind;
      bool removed;
      bool project; // below a repository folder
      bool elsewhere; // not below the first root (home)
    };
    struct NameMasks {
      std::uint64_t letters; // letterMask of the folded name: a name lacking a needle letter is skipped unread
      std::uint64_t starts;  // letterMask of the bytes that start a word in it
    };

    // Starts reading the pages of all names in large pieces and returns their number. A scan reads them one by one, and
    // they lie scattered.
    std::size_t fetchNames() const;
    bool run(const std::string& sql); // rolls back after an error
    // Every result goes through here: reports an error, and lets it fail the transaction it is in.
    int checked(int result) const;
    int step(sqlite3_stmt* stmt) const;
    // Not done once the transaction failed: SQLite may have ended it, and the write would be kept alone.
    void write(sqlite3_stmt* stmt);
    bool write(const char* sql);
    [[nodiscard]] std::int64_t number(const char* sql) const; // the first column of the first row, else 0
    [[nodiscard]] NameEntry* entryOf(std::int64_t id) const;
    void appendName(std::int64_t id, std::int64_t parent, std::string_view name, std::int64_t mtime, EntryType type) const;
    [[nodiscard]] bool belowRepo(std::size_t position) const;
    void changed(FileKind kind, std::string_view folded, bool isRoot); // for changes()
    void changed(std::size_t position);
    void findProgramFolders() const;
    [[nodiscard]] bool belowProgram(std::size_t position) const;

    sqlite3* m_db = nullptr;
    mutable bool m_damaged = false;
    mutable bool m_lost = false;   // something was not written since the file was opened
    mutable bool m_failed = false; // in the transaction that is open now
    bool m_writing = false;        // between begin() and commit()
    sqlite3_stmt* m_insert = nullptr;
    sqlite3_stmt* m_row = nullptr;
    sqlite3_stmt* m_parentOf = nullptr;
    sqlite3_stmt* m_child = nullptr;
    sqlite3_stmt* m_files = nullptr;
    // The largest id seen or given out: LiveIndex and the content lanes may still hold the id of a removed entry.
    std::int64_t m_lastId = 0;
    // Folded names (foldName), each followed by a NUL (names never hold one), so a match never spans two names.
    mutable std::string m_folded;
    // m_entries, m_offsets and m_masks run in parallel: a query scans only the dense array it needs.
    mutable std::vector<NameEntry> m_entries;
    mutable std::vector<std::uint32_t> m_offsets; // into m_folded
    mutable std::vector<NameMasks> m_masks;
    mutable std::size_t m_removed = 0;
    mutable bool m_loaded = false;
    std::array<std::uint64_t, static_cast<std::size_t>(FileKind::Other) + 1> m_changes{};
    std::vector<std::string> m_ownFolders;
    mutable std::vector<bool> m_programs; // by position: a folder of a program; found when it is asked for
    mutable bool m_programsKnown = false;
  };

} // namespace andromeda::index
