#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

namespace term::agent {

  using Json = nlohmann::json;
  using WallTime = std::chrono::system_clock::time_point;

  // One mode for the whole session (TASK-terminal step 9 state model). A turn that waits for a permission
  // answer is Working with a non-empty pending list.
  enum class Phase : std::uint8_t { Starting, Idle, Working, Cancelling, Failed };

  enum class ActionStatus : std::uint8_t { Pending, Running, Done, Failed, Rejected, Cancelled };

  struct Turn {
    std::string text;
    WallTime started;
    std::optional<WallTime> ended; // set when the turn ends, is cancelled or the agent exits
  };
  struct Prose {
    std::string text;
    bool streaming = true;
  };
  struct Note {
    std::string text;
  };
  struct DiffHunk {
    std::string path;
    std::optional<std::string> oldText; // empty: a new file
    std::string newText;
  };
  struct Action {
    std::string id;
    std::string kind; // ACP tool kind: read, edit, execute, search, ...
    std::string title;
    std::string command; // execute: rawInput.command
    std::vector<std::string> paths;
    std::optional<std::uint32_t> line; // 1-based line of the first location, when the agent sent one
    std::vector<DiffHunk> diffs;
    std::string output; // tail of the tool output
    ActionStatus status = ActionStatus::Running;
    WallTime started = std::chrono::system_clock::now();
    WallTime ended; // when the status became final (not Pending or Running); read only then
    std::uint32_t revision = 0; // counts the updates of the fields above
  };
  struct Option {
    std::string id;
    std::string name;
    std::string kind; // allow_once, allow_always, reject_once, reject_always
    std::string rule; // allow_always: the permission rule the name quotes, set apart by the view
  };
  struct Request {
    Json rpcId;
    std::string toolCallId;
    std::vector<Option> options;
    std::optional<std::string> answer; // option id, or "cancelled"
  };
  enum class StopKind : std::uint8_t { MaxTokens, MaxTurns, Refusal, Cancelled, Failed };
  struct Stop {
    StopKind kind;
    std::string message; // Failed: the cause in its first line, then the agent's log tail
    std::optional<int> exitCode; // Failed because the agent process exited
  };
  using Entry = std::variant<Turn, Prose, Note, Action, Request, Stop>;

  struct PlanEntry {
    std::string content;
    std::string status; // pending, in_progress, completed
  };

  // What the sidebar row says about the session.
  // Stopped: the user cancelled the turn; Limited: it hit a token or request limit; Declined: Claude refused it.
  enum class RowStatus : std::uint8_t { Starting, Ready, Working, NeedsPermission, Done, Declined, Limited, Stopped, Failed };

  // The agent session model: ACP input and user actions in, transcript and outgoing JSON-RPC out. No IO;
  // the client drains outbox() into the agent's stdin.
  class Session {
  public:
    // Request ids start at firstId; sessions that share one agent connection need disjoint ranges.
    explicit Session(std::string cwd, std::int64_t firstId = 1);

    // Agent side.
    void started(std::string sessionId);
    void update(const Json& params);           // session/update notification params
    void configure(const Json& options);       // ACP configOptions: the model's display name and the modes
    // Shift+Tab: asks the agent for the next mode; the agent's config_option_update confirms it.
    void cycleMode();
    void permission(Json rpcId, const Json& params); // session/request_permission request
    void promptDone(const std::string& stopReason);
    void promptFailed(const std::string& message);
    void exited(int status, std::string stderrTail);
    void restarting(); // Failed -> Starting: the client starts a new agent and loads the session
    // A JSON-RPC response; true when it answered a request this model sent (session/prompt).
    bool response(const Json& message);

    // User side. send() queues the text while a turn runs or the agent starts; after a failure it restarts the agent.
    bool send(std::string text);
    void cancel();
    // Answers the oldest open request with its n-th option (0-based); false when there is none.
    bool answer(std::size_t option);

    [[nodiscard]] Phase phase() const noexcept { return m_phase; }
    [[nodiscard]] RowStatus rowStatus() const noexcept;
    [[nodiscard]] const std::vector<Entry>& entries() const noexcept { return m_entries; }
    [[nodiscard]] const std::vector<PlanEntry>& plan() const noexcept { return m_plan; }
    struct Command {
      std::string name;        // "compact", without the slash
      std::string description; // empty when the agent sent none
    };
    [[nodiscard]] const std::vector<Command>& commands() const noexcept { return m_commands; }
    [[nodiscard]] const std::vector<std::size_t>& pending() const noexcept { return m_pending; }
    [[nodiscard]] const std::vector<std::string>& queued() const noexcept { return m_queued; }
    [[nodiscard]] const std::string& mode() const noexcept { return m_mode; }
    [[nodiscard]] std::uint64_t contextUsed() const noexcept { return m_used; }
    [[nodiscard]] std::uint64_t contextSize() const noexcept { return m_size; }
    // True only inside a running turn while Claude compacts the conversation.
    [[nodiscard]] bool compacting() const noexcept { return m_compacting; }
    void setCompacting(bool on) { m_compacting = on && m_phase == Phase::Working; }
    [[nodiscard]] const std::string& cwd() const noexcept { return m_cwd; }
    [[nodiscard]] const std::string& title() const noexcept { return m_title; }
    // "Opus 5.5"; empty until the agent reports its config options.
    [[nodiscard]] const std::string& model() const noexcept { return m_model; }
    struct Mode {
      std::string value;
      std::string name;        // "Manual"
      std::string description; // "Ask before edits and commands"
    };
    [[nodiscard]] const std::vector<Mode>& modes() const noexcept { return m_modes; }
    // The current mode's entry in modes(), or null when the agent sent none.
    [[nodiscard]] const Mode* currentMode() const;

    // Outgoing JSON-RPC messages since the last call, oldest first.
    std::vector<Json> takeOutbox();

  private:
    bool transition(Phase next);
    void startPrompt(std::string text);
    void endTurnTime();
    void endTurn(std::optional<Stop> stop);
    void closeRequests(const char* answer);
    void respond(Request& request, const std::string& optionId);
    Action* findAction(const std::string& id);
    void applyTool(Action& action, const Json& fields);

    std::string m_cwd;
    std::string m_sessionId;
    std::string m_title;
    std::string m_model;
    std::vector<Mode> m_modes;
    Phase m_phase = Phase::Starting;
    std::optional<StopKind> m_lastStop;
    std::vector<Entry> m_entries;
    std::vector<std::size_t> m_pending; // indices of unanswered Request entries, oldest first
    std::vector<std::string> m_queued;
    std::vector<PlanEntry> m_plan;
    std::vector<Command> m_commands;
    std::string m_mode;
    std::uint64_t m_used = 0;
    std::uint64_t m_size = 0;
    bool m_compacting = false;
    std::int64_t m_nextId = 1;
    std::optional<std::int64_t> m_promptId;
    std::vector<Json> m_outbox;
  };

  // A session in this phase waits on the agent and shows no progress of its own: the hang check applies.
  [[nodiscard]] constexpr bool waitsOnAgent(Phase phase) noexcept { return phase == Phase::Starting || phase == Phase::Cancelling; }

  // Hang check for one agent process. While it runs and a session waits on it, a deadline is armed kTimeout after
  // the wait began or the last agent message; when it passes, the host kills the agent and the exit fails the session.
  class HangWatch {
  public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kTimeout{30};

    // After a phase or process change. Returns true when the deadline changed.
    bool update(bool running, bool waiting, Clock::time_point now);
    // An agent message arrived; `waiting` is the state before the host handles it. Returns true when the deadline changed.
    bool message(bool running, bool waiting, Clock::time_point now);
    // True once when the deadline passed; disarms.
    [[nodiscard]] bool expired(Clock::time_point now);
    [[nodiscard]] std::optional<Clock::time_point> deadline() const noexcept { return m_deadline; }

  private:
    std::optional<Clock::time_point> m_deadline;
  };

} // namespace term::agent
