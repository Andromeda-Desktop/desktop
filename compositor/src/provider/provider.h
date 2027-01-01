#pragma once

#include "compositor_actions.h"
#include "policy/policy_context.h"
#include "protocols/ipc_channel.h"
#include "provider/agent_input.h"
#include "provider/agent_marks.h"
#include "provider/late_replies.h"
#include "provider/provider_port.h"

#include <cstdint>
#include <expected>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct wl_event_source;

namespace andromeda {

  class Output;
  struct PolicyContext;
  class View;
  class Workspace;

  // What the action handlers see: the desktop and the short ids (w<N>, ws<N>, out:<name>) the provider hands out.
  // A short id stays with its window or workspace until that object is destroyed, and is never reused.
  // The (at most) three of `candidates` nearest to `wanted` by edit distance, comma separated.
  std::string closestMatches(std::string_view wanted, std::vector<std::string> candidates);

  class ProviderContext final : public ProviderPort {
  public:
    explicit ProviderContext(const PolicyContext& context)
        : m_context(context), m_waits(context.model), m_pictures(context.model), m_input(*this), m_marks(*this) {}

    [[nodiscard]] const PolicyContext& policy() const override { return m_context; }
    [[nodiscard]] AgentInput& input() { return m_input; }
    [[nodiscard]] AgentMarks& marks() { return m_marks; }
    [[nodiscard]] ChangeWaits& waits() { return m_waits; }
    [[nodiscard]] WindowPictures& pictures() { return m_pictures; }

    std::vector<idl::Window> windows() override;
    std::vector<idl::Workspace> workspaces();
    std::vector<idl::Output> outputs();

    std::expected<View*, idl::Error> resolveWindow(const idl::Id& id, std::string_view example) override;
    idl::Window windowEntry(const View& view) override;
    idl::Workspace workspaceEntry(const Workspace& workspace);
    std::expected<void, idl::Error>
    runBound(std::string_view binds, std::string_view arg, std::string_view example) override;

  private:
    idl::Id windowId(const View& view);
    idl::Id workspaceId(const Workspace& workspace);

    const PolicyContext& m_context;
    // Keyed by the toplevel's ext-foreign-toplevel identifier and the workspace's protocol id: both are unique for the
    // object's lifetime, unlike its address.
    std::unordered_map<std::string, uint32_t> m_windowIds;
    std::unordered_map<std::string, uint32_t> m_workspaceIds;
    uint32_t m_nextWindowId = 1;
    uint32_t m_nextWorkspaceId = 1;
    ChangeWaits m_waits;
    WindowPictures m_pictures;
    AgentInput m_input;
    AgentMarks m_marks;
  };

  // The provider socket ($XDG_RUNTIME_DIR/andromeda-provider-<display>.sock): JSON lines, see tools/idl/gen.py and
  // .agent/TASK-vision-p0.md "Contracts". Each client gets hello and a snapshot, then events on real changes only.
  class Provider {
  public:
    enum class Family : uint8_t { Windows, Workspaces, Outputs };

    Provider(const PolicyContext& context, const std::string& waylandSocketName);
    ~Provider();

    Provider(const Provider&) = delete;
    Provider& operator=(const Provider&) = delete;

    // Called from the server's coalesced IPC idle sources. Costs nothing while no client is connected.
    void notifyChanged(Family family);
    // A window that a client observes changed.
    void windowChanged(const View& view) {
      m_context.waits().windowChanged(view);
      m_context.input().changed();
    }
    // The user pressed the stop key: an agent's input ends at once, and the agent service pauses the agents in the
    // user's windows too. False without a client.
    bool stopAgents();
    // The agent service may have to pause the agents while the screen is locked.
    void setLocked(bool locked);

  private:
    static constexpr size_t kMaxLineSize = 65536;

    struct Connection {
      Provider* owner = nullptr;
      int fd = -1;
      std::optional<ipc::ClientSlots::Slot> slot;
      wl_event_source* source = nullptr;
      ipc::LineReader input{kMaxLineSize};
      std::string output;
      size_t writeOffset = 0;
      uint64_t seq = 0;
      bool wantsWrite = false;
      bool dead = false;
      bool agentService = false; // isAgentService: it may call internal actions, and agents stop when it goes
    };
    static int onListenReadable(int fd, uint32_t mask, void* data);
    static int onConnectionEvent(int fd, uint32_t mask, void* data);
    static int onAcceptRested(void* data);

    void acceptConnections();
    void readLines(Connection& connection);
    void handleLine(Connection& connection, std::string_view line);
    void answer(Connection& connection, const nlohmann::json& id, idl::Outcome outcome);
    void send(Connection& connection, const nlohmann::json& message);
    void flush(Connection& connection);
    void reap();
    nlohmann::json collect(Family family);
    // Recomputes `family` and, when it changed, stores it and sends every client one event whose delta is a JSON
    // merge patch (RFC 7386) carrying the family's full list. Returns whether it changed.
    bool refresh(Family family, const nlohmann::json& cause);

    const PolicyContext& m_policy;
    ProviderContext m_context;
    std::string m_socketPath;
    int m_listenFd = -1;
    wl_event_source* m_listenSource = nullptr;
    wl_event_source* m_acceptRest = nullptr;
    ipc::ClientSlots m_slots{16};
    // A late reply holds a weak reference.
    std::vector<std::shared_ptr<Connection>> m_connections;
    // Snapshot state: {"windows": [...], "workspaces": [...], "outputs": [...]} as last sent.
    nlohmann::json m_state = nlohmann::json::object();
  };

} // namespace andromeda
