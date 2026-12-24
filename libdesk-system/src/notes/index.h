#pragma once

#include "notes/folder.h"
#include "notes/note.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// What the note list, the Key Points view and search need, read from the files and cached. The cache is never the only
// copy of anything. Every function may run on any thread, one at a time or not.
namespace desk::notes {

  // One note in a list. Every string is valid UTF-8.
  struct Row {
    std::filesystem::path path;
    std::string notebook;
    std::string id;
    std::string title;
    std::string preview;
    std::string picture; // the target of the first `![](...)`, as written
    std::string paper;   // of its desktop card, empty when it has none
    std::chrono::sys_time<std::chrono::nanoseconds> modified;
    std::size_t keyPoints = 0;
    std::size_t keyPointsDone = 0;
    bool editable = true;
    std::uint64_t device = 0; // with `inode` the file itself, which a move keeps
    std::uint64_t inode = 0;
    bool operator==(const Row&) const = default;
  };

  struct KeyPoint {
    std::filesystem::path path;
    std::string title;
    std::size_t index = 0;  // of the line
    std::string content;    // of the line, for Store::edit
    std::string text;       // its words
    bool check = false;
    bool done = false;
    std::optional<When> when;
    bool operator==(const KeyPoint&) const = default;
  };

  // `<cache>/andromeda/notes/index`.
  [[nodiscard]] std::filesystem::path defaultIndexFile();

  class Index {
  public:
    // Reads nothing: load() and refresh() do.
    Index(std::filesystem::path folder, std::filesystem::path cacheFile);

    // Takes the cache; false and empty when it is missing, old, damaged or of another folder.
    [[nodiscard]] bool load();
    [[nodiscard]] bool save() const;
    // Brings every note up to date by path, mtime and size, reading only what changed. `found` gets the rows read,
    // in batches. True when anything changed; a set `cancel` stops early.
    bool refresh(const std::atomic<bool>& cancel, const std::function<void(const std::vector<Row>&)>& found = {});
    // The same for one path, after a write or a file event.
    bool update(const std::filesystem::path& note);

    // Newest first.
    [[nodiscard]] std::vector<Row> rows() const;
    [[nodiscard]] std::vector<Row> deleted() const;
    [[nodiscard]] std::vector<KeyPoint> keyPoints() const;
    // Notes holding every word of the query, without regard to case, those with all of them in the title first.
    // Nothing when cancelled.
    [[nodiscard]] std::optional<std::vector<Row>>
    search(std::string_view query, const std::atomic<bool>& cancel) const;
    // Store::CopyCheck: another note holds `id` and is the original.
    [[nodiscard]] bool isCopy(const std::filesystem::path& note, std::string_view id) const;

  private:
    struct Entry {
      FileStamp stamp;
      Row row;
      std::vector<KeyPoint> keyPoints;
      std::string foldedTitle;
      std::string foldedText;
    };

    [[nodiscard]] static Entry makeEntry(const std::filesystem::path& path, const FileData& data);
    [[nodiscard]] std::optional<Entry> readEntry(const std::filesystem::path& path) const;
    [[nodiscard]] std::vector<const Entry*> ordered(bool deleted) const;

    std::filesystem::path m_folder;
    std::filesystem::path m_cacheFile;
    mutable std::mutex m_mutex;
    std::unordered_map<std::string, Entry> m_entries;
  };

} // namespace desk::notes
