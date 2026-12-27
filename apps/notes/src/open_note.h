#pragma once

#include "notes/store.h"
#include "page.h"

#include <array>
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
#include <utility>
#include <variant>
#include <vector>

namespace notes {

  using SessionId = std::uint64_t;

  // The two places a note is read: the main window's page and the window kept on top.
  enum class View : std::uint8_t { Main, Pinned };
  inline constexpr View kViews[] = {View::Main, View::Pinned};
  [[nodiscard]] constexpr View otherView(View view) { return view == View::Main ? View::Pinned : View::Main; }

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
  struct RestoreJob {
    SessionId id = 0;
    std::filesystem::path path;
  };
  // A change that came after its note was written: for editNote().
  struct EditJob {
    std::filesystem::path path;
    std::string noteId;
    LateEdits edits;
    bool asked = false; // the user's own change from Key Points, not a copy that came late
  };
  // Replaces the session's earlier timer.
  struct TimerJob {
    SessionId id = 0;
    std::chrono::milliseconds delay{};
  };
  // The shown note's text changed under the page: the page of `view`, which shares it with any other that shows it.
  struct AdoptJob {
    std::string body;
    View view = View::Main;
  };
  // The shown note became read-only, or editable again: show shownBody() anew in `view`, and share it from there.
  struct ReshowJob {
    View view = View::Main;
  };
  // A new note left empty; it goes for good if its file still holds exactly `made`.
  struct DiscardJob {
    SessionId id = 0;
    std::filesystem::path path;
    std::string made;
  };
  enum class Action : std::uint8_t { Move, Delete, Restore };
  // An action that is not going to happen: the note's text cannot be written.
  struct BlockedJob {
    Action action = Action::Move;
  };
  // A change that does not fit the text of its note.
  struct DroppedJob {
    bool asked = false; // as EditJob
  };
  using Job = std::variant<SaveJob, BesideJob, ReadJob, FollowJob, MoveJob, RemoveJob, RestoreJob, EditJob, TimerJob,
                           AdoptJob, ReshowJob, DiscardJob, BlockedJob, DroppedJob>;
  using Jobs = std::vector<Job>;

  enum class Trouble : std::uint8_t { None, NotSaved, SavedBeside };

  // Text that is in no file yet.
  struct Unsaved {
    SessionId id = 0;
    std::uint64_t revision = 0;
    std::filesystem::path path;
    std::string text; // the whole note, front matter included
  };

  // The front matter id of a note's text; empty when it has none.
  [[nodiscard]] std::string noteId(std::string_view text);

  // Both carry an id and they differ: the name of `base` holds another note by now.
  [[nodiscard]] bool otherNote(std::string_view base, std::string_view text);

  // No I/O: run a call's jobs in order before the next call; reply through the call named after the job, with its id.
  class OpenNotes {
  public:
    // The text of a view's page; it is the truth for the note that view shows. Two views of one note share a page text.
    using PageBody = std::function<std::string(View)>;
    // `folder`: the Notes folder.
    OpenNotes(PageBody page, std::filesystem::path folder);

    [[nodiscard]] bool holds(const std::filesystem::path& path) const;
    // A held note keeps its own text and ignores `text`; the caller puts shownBody() into the view's page at once.
    // `made`: the caller has just created it, so it is discarded if left before any text is typed. A note is left when
    // no view shows it.
    [[nodiscard]] Jobs show(
        const std::filesystem::path& path, std::string text, bool editable, bool made = false, View view = View::Main
    );
    [[nodiscard]] Jobs hide(View view = View::Main);

    [[nodiscard]] Jobs edited(View view = View::Main); // the user typed in the view's page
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
    [[nodiscard]] Jobs restore(const std::filesystem::path& path);

    // A change for the note shown as `id` that arrived after the page left it. A note that is gone drops it.
    [[nodiscard]] Jobs change(std::uint64_t note, LateEdits edits);
    // A change the user asks of a note by its path, shown or not. A note this holds takes it into its own text and is
    // written at once; any other goes to the file.
    [[nodiscard]] Jobs edit(const std::filesystem::path& path, const std::string& noteId, LateEdits edits);
    // Keeps the shown note from being discarded as empty until release() gets what this returns.
    [[nodiscard]] SessionId hold(View view = View::Main);
    [[nodiscard]] Jobs release(SessionId id);

    [[nodiscard]] Jobs saved(SessionId id, std::expected<std::string, desk::notes::Failure> result);
    [[nodiscard]] Jobs created(SessionId id, std::expected<desk::notes::Document, desk::notes::Failure> result);
    [[nodiscard]] Jobs read(SessionId id, std::expected<std::string, desk::notes::Failure> result);
    // The reply to a FollowJob, a MoveJob or a RestoreJob.
    [[nodiscard]] Jobs moved(SessionId id, std::expected<std::filesystem::path, desk::notes::Failure> result);
    [[nodiscard]] Jobs removed(SessionId id, std::expected<std::filesystem::path, desk::notes::Failure> result);
    [[nodiscard]] Jobs discarded(SessionId id, std::expected<bool, desk::notes::Failure> result);

    [[nodiscard]] const std::filesystem::path* shownPath(View view = View::Main) const;
    // The shown note is one just made that no text has been typed into.
    [[nodiscard]] bool shownFresh(View view = View::Main) const;
    [[nodiscard]] const std::string& shownBody(View view = View::Main) const;
    [[nodiscard]] bool shownEditable(View view = View::Main) const;
    // The shown note's front matter block.
    [[nodiscard]] const std::string& shownFront(View view = View::Main) const;
    // What the page calls the shown note: one number per note, never reused; 0 when none is shown.
    [[nodiscard]] std::uint64_t shownId(View view = View::Main) const;
    // The shown note's file was deleted and nothing typed is left to write.
    [[nodiscard]] bool shownGone(View view = View::Main) const;
    [[nodiscard]] Trouble trouble(View view = View::Main) const;
    // Some note's text cannot be written.
    [[nodiscard]] bool failing() const;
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
    struct Restore {};
    struct Refile {
      std::string notebook;
    };
    // Where the note a page id named lies now.
    struct Place {
      std::filesystem::path path;
      std::string noteId;
    };

    struct Session {
      std::filesystem::path path;
      std::uint64_t page = 0; // what the page calls the note
      std::string front;      // the front matter block
      std::string base;  // the whole text the file is known to hold
      std::string body;
      State state = Clean{};
      std::uint64_t revision = 0; // of the text
      std::uint64_t written = 0;  // the revision the file holds
      Wait wait = Wait::None;
      std::chrono::milliseconds retry = kFirstRetry;
      std::optional<std::variant<Delete, Refile, Restore>> after;
      Trouble trouble = Trouble::None;
      bool editable = true;
      bool renaming = false; // the file follows the title once the note is left
      bool stale = false;    // a file event came while the file could not be read
      bool fresh = false;    // just made, no text typed or read into it
      int failures = 0;      // writes that failed in a row
      int held = 0;          // copies and dialogs that still add to it
      desk::notes::Failure why = desk::notes::Failure::Io;
    };

    [[nodiscard]] Session* find(SessionId id);
    [[nodiscard]] const Session* shown(View view) const;
    [[nodiscard]] SessionId idOf(const std::filesystem::path& path) const;
    // The first view that shows the session; none: it is left.
    [[nodiscard]] std::optional<View> viewOf(SessionId id) const;
    [[nodiscard]] SessionId& shownIn(View view) { return m_shown[static_cast<std::size_t>(view)]; }
    // No view shows a session that is gone.
    void unshow(SessionId id);
    // Takes a change into the text held here, to be written after `wait`; false when it does not fit.
    [[nodiscard]] bool amend(SessionId id, Session& session, const LateEdits& edits, Wait wait, Jobs& jobs);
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
    // The store rewrote the note's relative targets for its new folder; the text held here follows.
    void retarget(SessionId id, Session& session, const std::filesystem::path& from, const std::filesystem::path& to,
                  Jobs& jobs);
    void relocate(const std::filesystem::path& from, const std::filesystem::path& to);
    void forget(const std::filesystem::path& path);
    void late(std::uint64_t note, LateEdits edits, Jobs& jobs);
    void releaseLate(Jobs& jobs);
    // A move, delete or restore of a note with no session.
    [[nodiscard]] SessionId loose(const std::filesystem::path& path);

    PageBody m_page;
    std::filesystem::path m_folder;
    std::map<std::uint64_t, Place> m_places; // every note the page was given, until it is deleted for good
    std::uint64_t m_nextPlace = 1;
    std::map<SessionId, std::filesystem::path> m_loose;
    std::vector<std::pair<std::uint64_t, LateEdits>> m_late; // waiting for a note on the move
    std::map<SessionId, Session> m_sessions;
    std::array<SessionId, 2> m_shown{}; // by View
    SessionId m_next = 1;
    bool m_closing = false;
  };

} // namespace notes
