#pragma once

#include "core/files/directory_watcher.h"
#include "notes/attach.h"
#include "notes/index.h"
#include "notes/store.h"
#include "page.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace notes {

  // Everything the window lists, as the files were at one moment.
  struct Catalogue {
    std::vector<desk::notes::Row> rows;    // newest first
    std::vector<desk::notes::Row> deleted; // newest first
    std::vector<std::string> notebooks;    // by name
    std::vector<desk::notes::ListedNote> listed; // the notes with listed lines, as in `rows`
    std::vector<desk::notes::ListedLine> lines;  // theirs, for linesOf
    std::vector<std::filesystem::path> folders;  // those that can hold notes, "" is the Notes folder
    bool readable = true;
    bool scanning = true; // the first look at the files still runs

    // Takes the rows and their listed lines.
    void take(desk::notes::Listing listing) {
      rows = std::move(listing.rows);
      listed = std::move(listing.notes);
      lines = std::move(listing.lines);
    }
    [[nodiscard]] std::span<const desk::notes::ListedLine> linesOf(const desk::notes::ListedNote& note) const {
      return std::span(lines).subspan(note.first, note.count);
    }
  };

  // The note an earlier run remembers by path, id, device, inode and time: the same file wherever it lies now, else the
  // note of its id at its path, where another program can have written a new file. Null: it is gone.
  [[nodiscard]] const desk::notes::Row* foundAgain(const desk::notes::Row& was, const Catalogue& now);

  // A rename event counts only while this holds: a note made at the old name since is another note.
  [[nodiscard]] bool noteGone(const std::filesystem::path& folder, const std::filesystem::path& note);

  // Store::save, refused when the name holds another note by now: a note's text never goes into another's file.
  [[nodiscard]] std::expected<desk::notes::Document, desk::notes::Failure> saveNote(
      desk::notes::Store& store, const std::filesystem::path& note, std::string_view base, std::string_view next
  );

  // The edits, in order, to the note at `note` while it is still the one with `id`: Missing when it is not.
  [[nodiscard]] std::expected<void, desk::notes::Failure> editNote(
      desk::notes::Store& store, const std::filesystem::path& folder, const std::filesystem::path& note,
      std::string_view id, const LateEdits& edits
  );

  // Owns Store, Index, watches and worker: calls return at once, work runs in call order, callbacks on the app loop.
  class Library {
  public:
    template <typename T> using Reply = std::function<void(std::expected<T, desk::notes::Failure>)>;

    struct Events {
      std::function<void(std::shared_ptr<const Catalogue>)> catalogue;
      std::function<void(const std::filesystem::path& note)> fileChanged;
      std::function<void(const std::filesystem::path& from, const std::filesystem::path& to)> fileRenamed;
    };

    // Texts kept in `unsaved` become notes again before the first scan.
    Library(std::filesystem::path folder, std::filesystem::path cacheFile, std::filesystem::path unsaved, Events events);
    // Finishes every queued write first.
    ~Library();
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;

    [[nodiscard]] const std::filesystem::path& folder() const { return m_folder; }
    // The app loop polls it; its events keep the catalogue current.
    [[nodiscard]] DirectoryWatcher& watcher() { return m_watcher; }

    void read(std::filesystem::path note, Reply<std::string> reply);
    void save(std::filesystem::path note, std::string base, std::string next, Reply<std::string> reply);
    void create(std::string notebook, std::string text, Reply<desk::notes::Document> reply);
    void followTitle(std::filesystem::path note, Reply<std::filesystem::path> reply);
    void move(std::filesystem::path note, std::string notebook, Reply<std::filesystem::path> reply);
    void remove(std::filesystem::path note, Reply<std::filesystem::path> reply);
    void restore(std::filesystem::path note, Reply<std::filesystem::path> reply);
    void deleteForever(std::filesystem::path note, Reply<void> reply);
    void edit(std::filesystem::path note, std::string id, LateEdits edits, Reply<void> reply);
    // Keeps files for a note: the reply gets each one's path below the folder, or the first that failed.
    void attach(std::vector<desk::notes::Attachment> files, Reply<std::vector<std::filesystem::path>> reply);
    // The reply gets the folder's name.
    void createNotebook(std::string name, Reply<std::string> reply);
    // Deletes for good a new note that still holds exactly `made`; false when it stays.
    void discardEmpty(std::filesystem::path note, std::string made, Reply<bool> reply);
    // Writes `text`, of a note in the folder `from` below the notes, to a file of the user's choosing, anywhere:
    // its relative targets name the same files from there.
    void writeCopy(std::filesystem::path file, std::filesystem::path from, std::string text, Reply<void> reply);
    // Keeps a text that could not be written, for the next start.
    void keep(std::filesystem::path note, std::string text);
    // Only the latest query replies.
    void search(std::string query, std::function<void(std::vector<desk::notes::Row>)> reply);
    void cancelSearch();

    // Blocks until the queue is empty and runs the replies that wait. Only for the end of the process.
    void finish();

  private:
    using Task = std::function<void()>;

    void queue(Task task);
    void post(Task reply);
    void deliver();
    void work();
    void scan();
    void startScan();
    void wantCatalogue();
    void publish();
    [[nodiscard]] bool listed(const std::filesystem::path& note) const;
    void catchUp(const std::filesystem::path& folder);
    void reindex(const std::filesystem::path& note);
    template <typename T> void answer(Reply<T> reply, std::expected<T, desk::notes::Failure> result);
    void touched(const std::filesystem::path& note);
    void reportRename(const std::filesystem::path& from, const std::filesystem::path& to);
    void watch(const std::vector<std::filesystem::path>& folders);
    void onEvent(const std::filesystem::path& folder, DirectoryWatcher::Event event, const std::string& name,
                 const std::string& newName);

    std::filesystem::path m_folder;
    std::filesystem::path m_unsaved;
    Events m_events;
    desk::notes::Index m_index;
    desk::notes::Store m_store;
    DirectoryWatcher m_watcher;
    std::map<std::filesystem::path, DirectoryWatcher::WatchId> m_watches;
    bool m_watched = false; // the folders of a first catalogue have their watches

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_drained;
    std::deque<Task> m_tasks;
    std::deque<Task> m_replies;
    bool m_busy = false;
    bool m_stopping = false;

    // A note of a catalogue that is no longer at its path: moved, or gone.
    struct Missed {
      desk::notes::Row row;
      std::uint64_t since = 0; // the publish that missed it first
    };

    // Worker only.
    bool m_catalogueDue = false;
    std::shared_ptr<const Catalogue> m_listed; // the last published
    std::map<std::filesystem::path, Missed> m_missed;
    std::uint64_t m_publishes = 0;
    std::uint64_t m_confirmed = 0; // the events that came with the publishes up to this one are all read

    std::atomic<bool> m_scanning{true};
    std::atomic<bool> m_scanQueued{false};
    std::atomic<bool> m_cancelScan{false};
    std::shared_ptr<std::atomic<bool>> m_search;

    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
    std::thread m_scanner;
    std::thread m_worker; // last: it uses everything above
  };

} // namespace notes
