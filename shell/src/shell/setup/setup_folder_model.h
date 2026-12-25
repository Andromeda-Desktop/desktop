#pragma once

#include "core/latest_request.h"
#include "shell/setup/setup_client.h"

#include <cstdint>
#include <optional>
#include <set>
#include <vector>

// When the kept folder is written, without any I/O.
namespace setup {

  enum class FolderState : std::uint8_t {
    Off,
    Asking,   // whether a folder is kept is being asked
    Retrying, // that question failed; waiting to ask again
    Parked,   // it failed too often; asked again when the settings change
    Idle,
    Settling,     // something changed; waiting for a quiet spell
    Writing,      // a run is on its way
    WritingAgain, // a run is on its way and something changed since it started
  };
  enum class FolderEvent : std::uint8_t {
    Ask,        // at start, and after a change of ours
    Unanswered, // the question failed
    Settings,   // the settings changed
    Kept,
    Dropped,
    Changed,
    Due,
    Ended,
  };
  // What the owner does with an event.
  enum class FolderEffect : std::uint8_t {
    None,
    Ask,      // stop waiting and ask whether a folder is kept
    Retry,    // wait, then ask again
    Wait,     // start the quiet spell and its longest wait
    Postpone, // start the quiet spell again
    Run,      // stop waiting and run
    Stop,     // stop waiting and watching
  };
  struct FolderStep {
    FolderState next;
    FolderEffect effect;
  };
  inline constexpr int kFolderRetries = 5;
  [[nodiscard]] FolderStep folderStep(FolderState state, FolderEvent event, int retried);

  // Why the folder is not up to date, as far as the user can act on it.
  enum class FolderProblem : std::uint8_t { Newer, Missing, NoSpace, Other };
  [[nodiscard]] FolderProblem folderProblem(const Error& error, bool folderThere);

  // What one of the files a write writes itself holds, as far as a change of it shows.
  struct FileStamp {
    bool there = false;
    std::uint64_t size = 0;
    std::int64_t modified = 0; // nanoseconds
    std::uint64_t inode = 0;
    bool operator==(const FileStamp&) const = default;
  };
  using FileStamps = std::vector<FileStamp>;

  class FolderModel {
  public:
    [[nodiscard]] FolderState state() const noexcept { return m_state; }

    FolderEffect ask() { return step(FolderEvent::Ask); }
    FolderEffect unanswered() { return step(FolderEvent::Unanswered); }
    FolderEffect settings() { return step(FolderEvent::Settings); }
    FolderEffect kept() { return step(FolderEvent::Kept); }
    FolderEffect dropped() { return step(FolderEvent::Dropped); }
    // Something an export reads changed.
    FolderEffect changed() { return step(FolderEvent::Changed); }
    FolderEffect due() { return step(FolderEvent::Due); }
    // A new watch list: what it adds may have changed before it was watched.
    FolderEffect watched(const WatchList& list);
    // An event on one of the write's own files. While a run is on its way it says nothing: the status asked after
    // the write sees it. Later it counts when the files do not hold what the run left.
    FolderEffect ownChanged(const FileStamps& now);

    // The run that FolderEffect::Run asked for carries this ticket.
    [[nodiscard]] LatestRequest::Ticket ticket() const noexcept { return m_ticket; }
    [[nodiscard]] bool current(LatestRequest::Ticket ticket) const noexcept { return m_runs.current(ticket); }
    // The write has answered: what its own files hold before the status is asked.
    void wrote(LatestRequest::Ticket ticket, FileStamps left);
    // The status has answered too. A late run does nothing.
    FolderEffect ended(LatestRequest::Ticket ticket, const FileStamps& now);

    // True the first time the folder's documents are seen changed from outside in this way.
    [[nodiscard]] bool announce(bool outside, const FileStamps& documents);
    // The user knows about these documents already: they chose the folder that holds them.
    void known(const FileStamps& documents) { m_announced = documents; }

    // True the first time this kind of problem shows since the last success.
    [[nodiscard]] bool complain(FolderProblem problem) { return m_complained.insert(problem).second; }
    // All is well again; true when something was complained about.
    [[nodiscard]] bool recovered() {
      const bool complained = !m_complained.empty();
      m_complained.clear();
      return complained;
    }

  private:
    FolderEffect step(FolderEvent event);

    FolderState m_state = FolderState::Off;
    LatestRequest m_runs;
    LatestRequest::Ticket m_ticket;
    FileStamps m_left;
    WatchList m_watched;
    std::optional<FileStamps> m_announced;
    std::set<FolderProblem> m_complained;
    int m_retried = 0;
  };

} // namespace setup
