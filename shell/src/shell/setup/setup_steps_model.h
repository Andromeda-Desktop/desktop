#pragma once

#include "core/latest_request.h"
#include "shell/setup/setup_client.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// What happens to the steps of a setup after it is kept, without any I/O.
namespace setup {

  enum class RunnerState : std::uint8_t {
    Idle,      // no step is open
    Offered,   // open steps wait for the user to start them
    Marking,   // the helper is being told that a step runs
    Working,   // the step's action runs
    Asking,    // the package transaction waits for an answer
    Recording, // the helper is being told how a step ended
    Failed,    // a step failed: try again or skip
    ByHand,    // only names to install by hand are left
  };

  // What the owner does after an event.
  struct RunnerEffect {
    enum class Kind : std::uint8_t {
      None,
      Mark,   // tell the helper that `id` runs
      Run,    // run the action of `id`
      Answer, // answer the transaction's questions with yes
      Record, // drop the action and tell the helper `id` is now `to`
      Read,   // ask the helper what is still open
      Resync, // the helper's answer was lost: ask it for the list again
    };
    Kind kind = Kind::None;
    StepId id = StepId::Language;
    StepPhase to = StepPhase::Done;
    std::string message; // why it failed
    bool operator==(const RunnerEffect&) const = default;
  };

  struct ActionEnd {
    enum class Kind : std::uint8_t { Done, Failed, Asks };
    Kind kind = Kind::Done;
    std::string message; // why it failed
  };

  // Why a step failed, as far as the words for it differ.
  enum class StepProblem : std::uint8_t {
    NoInternet,
    Server,
    DiskFull,
    Busy,
    SignIn,
    Signature,
    Service,
    News,          // unread distribution news block the transaction
    NotFound,     // an app of the setup is in no source
    Stopped,      // the user stopped it
    NotAvailable, // this system cannot do it (language not installed)
    Other,
  };

  // What a failed step's message is written with when the shell words it itself.
  inline constexpr std::string_view kStoppedMessage = "stopped by the user";
  inline constexpr std::string_view kNotFoundMessage = "not found: ";

  // `message` is what the step keeps: a D-Bus error as "name: text", or the text alone.
  [[nodiscard]] StepProblem stepProblem(std::string_view message);

  struct StepsText {
    std::string title;
    std::string body; // may be empty
  };

  class StepsModel {
  public:
    [[nodiscard]] RunnerState state() const noexcept { return m_state; }
    [[nodiscard]] const StepList& list() const noexcept { return m_list; }
    // The step the state is about; null when Idle.
    [[nodiscard]] const Step* current() const;
    // Set when the helper itself refused: the words are its own then, not the step's message.
    [[nodiscard]] const std::optional<Error>& helperError() const noexcept { return m_error; }
    // Apps are being installed: no other setup may be applied now.
    [[nodiscard]] bool installing() const;
    // The action that RunnerEffect::Run or Answer asked for carries this ticket.
    [[nodiscard]] LatestRequest::Ticket ticket() const noexcept { return m_ticket; }
    // True once after a run that the user started came to a stop: all done, or waiting for them.
    [[nodiscard]] bool takeStopped() { return std::exchange(m_stopped, false); }

    // The steps a `keep` answered with: they run.
    RunnerEffect took(StepList list);
    // What the helper lists as open, or nothing: offered, never started.
    RunnerEffect read(std::optional<StepList> list);
    // Continue, or Try again.
    RunnerEffect start();
    // Skip, or Done for the apps to install by hand.
    RunnerEffect skip();
    // Stops the step that can be stopped.
    RunnerEffect cancel();
    RunnerEffect accept();
    // Another setup is about to be applied: nothing more starts until release().
    RunnerEffect hold();
    void release() { m_held = false; }

    // The helper's answer to Mark.
    RunnerEffect marked(Result<StepList> result);
    // The action has ended or asks; a late ticket changes nothing.
    RunnerEffect finished(LatestRequest::Ticket ticket, ActionEnd end);
    // The question was answered elsewhere and the transaction runs again.
    void resumed(LatestRequest::Ticket ticket);
    // The helper's answer to Record.
    RunnerEffect recorded(Result<StepList> result);
    // The helper's answer to Resync.
    RunnerEffect resynced(Result<StepList> result);

  private:
    [[nodiscard]] bool busy() const;
    [[nodiscard]] std::optional<StepId> firstOpen() const;
    void adopt(StepList list);
    // Goes on with the first open step of a run that the user started.
    RunnerEffect advance();
    RunnerEffect begin();
    // Shows the first open step and starts nothing.
    RunnerEffect settle();
    RunnerEffect record(StepPhase to, std::string message);
    RunnerEffect skipCurrent();
    RunnerEffect takeNext();
    RunnerEffect helperFailed(const Error& error);
    void stop();

    RunnerState m_state = RunnerState::Idle;
    StepList m_list;
    std::optional<StepId> m_current;
    std::optional<StepList> m_next; // kept while a step of another setup was on its way
    std::optional<Error> m_error;
    LatestRequest m_actions;
    LatestRequest::Ticket m_ticket;
    bool m_chain = false; // the user started this run: the next step follows by itself
    bool m_held = false;
    bool m_stale = false; // the list may be behind the helper's: nothing starts from it
    bool m_skipAfterFail = false; // a step the helper holds as running is failed first, then skipped
    bool m_skipAll = false;       // every offered step but the names to install by hand
    bool m_stopped = false;
  };

} // namespace setup
