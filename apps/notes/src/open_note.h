#pragma once

#include "notes/store.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace notes {

  using SessionId = std::uint64_t;

  inline constexpr auto kSaveDelay = std::chrono::milliseconds(800);
  inline constexpr auto kFirstRetry = std::chrono::milliseconds(2000);
  inline constexpr auto kSlowestRetry = std::chrono::milliseconds(30000);

  struct SaveJob {
    SessionId id = 0;
    std::filesystem::path path;
    std::string base;
    std::string next;
  };
  // A new note beside one whose text cannot be written into it.
  struct BesideJob {
    SessionId id = 0;
    std::string notebook;
    std::string text;
  };
  struct ReadJob {
    SessionId id = 0;
    std::filesystem::path path;
  };
  struct FollowJob {
    SessionId id = 0;
    std::filesystem::path path;
  };
  struct MoveJob {
    SessionId id = 0;
    std::filesystem::path path;
    std::string notebook;
  };
  struct RemoveJob {
    SessionId id = 0;
    std::filesystem::path path;
  };
  // Replaces the session's earlier timer.
  struct TimerJob {
    SessionId id = 0;
    std::chrono::milliseconds delay{};
  };
  // The shown note's text changed under the page.
  struct AdoptJob {
    std::string body;
  };
  // The shown note became read-only, or editable again: show shownBody() anew.
  struct ReshowJob {};
  // A new note left empty; it goes for good if its file still holds exactly `made`.
  struct DiscardJob {
    SessionId id = 0;
    std::filesystem::path path;
    std::string made;
  };
  // A move or delete that is not going to happen: the note's text cannot be written.
  struct BlockedJob {
    bool deleting = false;
  };
  using Job = std::variant<SaveJob, BesideJob, ReadJob, FollowJob, MoveJob, RemoveJob, TimerJob, AdoptJob, ReshowJob,
                           DiscardJob, BlockedJob>;
  using Jobs = std::vector<Job>;

  enum class Trouble : std::uint8_t { None, NotSaved, SavedBeside };

  // Text that is in no file yet.
  struct Unsaved {
    SessionId id = 0;
    std::uint64_t revision = 0;
    std::filesystem::path path;
    std::string text; // the whole note, front matter included
  };

  // Both carry an id and they differ: the name of `base` holds another note by now.
  [[nodiscard]] bool otherNote(std::string_view base, std::string_view text);

  // No I/O: run a call's jobs in order before the next call; reply through the call named after the job, with its id.
  class OpenNotes {
  public:
    // The page's text; it is the truth for the shown note.
    using PageBody = std::function<std::string()>;
    explicit OpenNotes(PageBody page);

    [[nodiscard]] bool holds(const std::filesystem::path& path) const;
    // A held note keeps its own text and ignores `text`; the caller puts shownBody() into the page at once.
    // `made`: the caller has just created it, so it is discarded if left before any text is typed.
    [[nodiscard]] Jobs show(const std::filesystem::path& path, std::string text, bool editable, bool made = false);
    [[nodiscard]] Jobs hide();

    [[nodiscard]] Jobs edited();
    [[nodiscard]] Jobs timer(SessionId id);
    // Saves at once: the window lost focus.
    [[nodiscard]] Jobs flush();
    // The window or the process wants to end; it may once idle().
    [[nodiscard]] Jobs close();
    [[nodiscard]] bool idle() const;
    // The close is given up; writing goes on.
    void keepOpen() { m_closing = false; }
    // While closing: why a note's text could not be written twice in a row.
    [[nodiscard]] std::optional<desk::notes::Failure> stuck() const;
    [[nodiscard]] std::vector<Unsaved> unsaved();
    // Gives up the text of `id`, unless it changed after `revision`.
    void drop(SessionId id, std::uint64_t revision);

    // A file event.
    [[nodiscard]] Jobs changed(const std::filesystem::path& path);
    [[nodiscard]] Jobs renamed(const std::filesystem::path& from, const std::filesystem::path& to);

    [[nodiscard]] Jobs move(const std::filesystem::path& path, const std::string& notebook);
    [[nodiscard]] Jobs remove(const std::filesystem::path& path);

    [[nodiscard]] Jobs saved(SessionId id, std::expected<std::string, desk::notes::Failure> result);
    [[nodiscard]] Jobs created(SessionId id, std::expected<desk::notes::Document, desk::notes::Failure> result);
    [[nodiscard]] Jobs read(SessionId id, std::expected<std::string, desk::notes::Failure> result);
    // The reply to a FollowJob or a MoveJob.
    [[nodiscard]] Jobs moved(SessionId id, std::expected<std::filesystem::path, desk::notes::Failure> result);
    [[nodiscard]] Jobs removed(SessionId id, std::expected<std::filesystem::path, desk::notes::Failure> result);
    [[nodiscard]] Jobs discarded(SessionId id, std::expected<bool, desk::notes::Failure> result);

    [[nodiscard]] const std::filesystem::path* shownPath() const;
    // The shown note is one just made that no text has been typed into.
    [[nodiscard]] bool shownFresh() const;
    [[nodiscard]] const std::string& shownBody() const;
    [[nodiscard]] bool shownEditable() const;
    // The shown note's file was deleted and nothing typed is left to write.
    [[nodiscard]] bool shownGone() const;
    [[nodiscard]] Trouble trouble() const;
    [[nodiscard]] std::size_t held() const { return m_sessions.size(); }

  private:
    struct Clean {};
    struct Dirty {};
    struct Writing {
      std::string sent;
      std::uint64_t revision = 0;
      bool beside = false;
    };
    struct Merging {
      bool moved = false; // the read is of a name the note has left
    };
    struct Moving {};
    struct Gone {};
    using State = std::variant<Clean, Dirty, Writing, Merging, Moving, Gone>;

    enum class Wait : std::uint8_t { None, Debounce, Retry };

    struct Delete {};
    struct Refile {
      std::string notebook;
    };

    struct Session {
      std::filesystem::path path;
      std::string front; // the front matter block
      std::string base;  // the whole text the file is known to hold
      std::string body;
      State state = Clean{};
      std::uint64_t revision = 0; // of the text
      std::uint64_t written = 0;  // the revision the file holds
      Wait wait = Wait::None;
      std::chrono::milliseconds retry = kFirstRetry;
      std::optional<std::variant<Delete, Refile>> after;
      Trouble trouble = Trouble::None;
      bool editable = true;
      bool renaming = false; // the file follows the title once the note is left
      bool stale = false;    // a file event came while the file could not be read
      bool fresh = false;    // just made, no text typed or read into it
      int failures = 0;      // writes that failed in a row
      desk::notes::Failure why = desk::notes::Failure::Io;
    };

    [[nodiscard]] Session* find(SessionId id);
    [[nodiscard]] const Session* shown() const;
    [[nodiscard]] SessionId idOf(const std::filesystem::path& path) const;
    void sync();
    // Takes a whole note text into the session; the page follows when it is shown.
    void put(SessionId id, Session& session, const std::string& text, bool editable, Jobs& jobs);
    void rest(Session& session);
    void write(SessionId id, Session& session, Jobs& jobs);
    void reread(SessionId id, Session& session, Jobs& jobs);
    void fail(SessionId id, Session& session, desk::notes::Failure why, Jobs& jobs);
    // Drops a waiting move or delete, and says so.
    void block(Session& session, Jobs& jobs);
    void settle(SessionId id, Jobs& jobs);
    void settleAll(Jobs& jobs);

    PageBody m_page;
    std::map<SessionId, Session> m_sessions;
    SessionId m_shown = 0;
    SessionId m_next = 1;
    bool m_closing = false;
  };

} // namespace notes
