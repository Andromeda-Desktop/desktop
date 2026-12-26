#pragma once

#include "notes/folder.h"
#include "notes/note.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// What the note list, the Key Points view, search and the reminders need, read from the files and cached. The cache is
// never the only copy of anything. Every function may run on any thread, one at a time or not.
namespace desk::notes {

  // One note in a list. Every string is valid UTF-8.
  struct Row {
    std::filesystem::path path;
    std::string notebook;
    std::string id;
    std::string title;
    std::string preview;
    std::string picture; // the target of the first `![](...)`, as written but without `<>` and title
    std::string paper;   // of its desktop card, empty when it has none
    std::chrono::sys_time<std::chrono::nanoseconds> modified;
    std::size_t keyPoints = 0;
    std::size_t keyPointsDone = 0;
    bool editable = true;
    std::uint64_t device = 0; // with `inode` the file itself, which a move keeps
    std::uint64_t inode = 0;
    bool operator==(const Row&) const = default;
  };

  // A line that Key Points or Today can list: a key point, or a line with a day.
  struct ListedLine {
    std::size_t index = 0;  // of the line
    std::string content;    // of the line, for Store::edit
    std::string text;       // its words
    bool key = false;       // marked as a key point
    bool check = false;
    bool done = false;
    std::optional<When> when;
    bool operator==(const ListedLine&) const = default;
  };

  struct NoteName {
    std::filesystem::path path;
    std::string title;
  };

  // Where quick capture can write, besides a new note.
  struct CaptureTargets {
    std::optional<NoteName> last;  // the note last written in
    std::optional<NoteName> today; // the note of that day, the older of two
  };

  // The listed lines of one note: its row, and where they are among the lines.
  struct ListedNote {
    std::size_t row = 0;
    std::size_t first = 0;
    std::size_t count = 0;
    bool operator==(const ListedNote&) const = default;
  };

  // The notes outside Recently Deleted and their listed lines, as they were at one moment.
  struct Listing {
    std::vector<Row> rows;         // newest first
    std::vector<ListedNote> notes; // those with listed lines, as in `rows`
    std::vector<ListedLine> lines; // those of one note together, in its order
    bool operator==(const Listing&) const = default;
  };

  // A line's day and time as written: local wall time.
  using LocalTime = std::chrono::local_time<std::chrono::minutes>;

  // The time of an open line of a note outside Recently Deleted.
  struct TimedLine {
    std::filesystem::path path;
    LocalTime at;
    std::chrono::sys_time<std::chrono::nanoseconds> written; // when the note's file was last written
    bool operator==(const TimedLine&) const = default;
  };

  // The words of a line as a list shows them, in valid UTF-8: no marks and no picture, whose target `picture` gets.
  [[nodiscard]] std::string wordsOf(const Line& line, std::string* picture = nullptr);

  // The day and time of a line that has both and is not ticked.
  [[nodiscard]] std::optional<LocalTime> openTime(const Line& line);

  // `<cache>/andromeda/notes/index`.
  [[nodiscard]] std::filesystem::path defaultIndexFile();

  class Index {
  public:
    // Marks holds of each note its title, ids, counts and times: no preview, picture or listed line, search finds
    // nothing, and there is no cache.
    enum class Holds : std::uint8_t { Text, Marks };

    // Reads nothing: load() and refresh() do.
    Index(std::filesystem::path folder, std::filesystem::path cacheFile, Holds holds = Holds::Text);

    // Takes the cache; false and empty when it is missing, old, damaged or of another folder. It reads what the lists
    // show: the text that search needs, most of the file, follows with the first refresh(), search() or save(). Notes
    // whose text turns out damaged are read again by refresh().
    [[nodiscard]] bool load();
    [[nodiscard]] bool save() const;
    // Brings every note up to date by path, mtime and size, reading only what changed. `found` gets the rows read,
    // in batches. `appeared` gets the timed lines a note did not have before. True when anything changed; a set
    // `cancel` stops early.
    bool refresh(
        const std::atomic<bool>& cancel, const std::function<void(const std::vector<Row>&)>& found = {},
        std::vector<TimedLine>* appeared = nullptr
    );
    // The same for one path, after a write or a file event.
    bool update(const std::filesystem::path& note, std::vector<TimedLine>* appeared = nullptr);

    // Newest first.
    [[nodiscard]] std::vector<Row> rows() const;
    [[nodiscard]] std::vector<Row> deleted() const;
    [[nodiscard]] Listing listing() const;
    // The key points of one note; a Marks index reads it.
    [[nodiscard]] std::vector<ListedLine> keyPoints(const std::filesystem::path& note) const;
    // The open timed lines from `from` to `to`, both counted, by time.
    [[nodiscard]] std::vector<TimedLine> timed(LocalTime from, LocalTime to) const;
    // The first such time from `from` on.
    [[nodiscard]] std::optional<LocalTime> nextTimed(LocalTime from) const;
    // Notes holding every word of the query, without regard to case, those with all of them in the title first.
    // Nothing when cancelled.
    [[nodiscard]] std::optional<std::vector<Row>>
    search(std::string_view query, const std::atomic<bool>& cancel) const;
    // Store::CopyCheck: another note holds `id` and is the original.
    [[nodiscard]] bool isCopy(const std::filesystem::path& note, std::string_view id) const;
    [[nodiscard]] CaptureTargets captureTargets(std::chrono::year_month_day day) const;

  private:
    struct Words {
      std::string preview;
      std::string picture;
      std::string foldedTitle;
      std::optional<std::string> foldedText; // nullopt while it is only in the cache file
      std::vector<ListedLine> lines;
    };

    // The text part of the cache file that load() left unread.
    struct CachedText {
      std::ifstream file; // at its first byte
      std::uint64_t size = 0;
      std::uint64_t sum = 0;
      std::vector<std::string> paths; // whose texts follow each other
    };

    struct Entry {
      FileStamp stamp;
      // Title, id, paper, notebook and, of a day's note, `<day> <created>`, each ended by a NUL: one block for all.
      std::string names;
      std::uint32_t keyPoints = 0;
      std::uint32_t keyPointsDone = 0;
      bool editable = true;
      std::vector<LocalTime> timed; // sorted
      std::unique_ptr<Words> words; // null in a Marks index
    };

    using Item = std::pair<const std::string, Entry>;

    [[nodiscard]] static Entry makeEntry(const std::filesystem::path& path, const FileData& data, Holds holds);
    [[nodiscard]] static Row rowOf(const std::string& path, const Entry& entry);
    static void addAppeared(
        const std::string& path, const Entry& entry, const Entry* before, std::vector<TimedLine>& appeared
    );
    [[nodiscard]] std::optional<Entry> readEntry(const std::filesystem::path& path) const;
    [[nodiscard]] std::vector<const Item*> ordered(bool deleted) const;
    // Gives every entry its text; needs the lock.
    void readCachedText() const;

    std::filesystem::path m_folder;
    std::filesystem::path m_cacheFile;
    Holds m_holds;
    mutable std::mutex m_mutex;
    mutable std::unordered_map<std::string, Entry> m_entries;
    mutable std::optional<CachedText> m_cachedText;
  };

} // namespace desk::notes
