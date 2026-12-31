#include "server/ipc.h"

#include "config/config.h"
#include "core/animation_loop.h"
#include "core/color.h"
#include "core/json_text.h"
#include "core/log.h"
#include "input/cursor.h"
#include "output/output.h"
#include "overview/overview.h"
#include "protocols/xdg_dirs.h"
#include "seat/keyboards.h"
#include "server/ipc_commands.h"
#include "server/server.h"
#include "server/socket_recovery.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <bit>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>
#include <wayland-server-core.h>

namespace andromeda {

  namespace {
    constexpr Logger kLog("ipc");
    // A subscriber that stops reading must not grow the compositor's heap without bound.
    constexpr size_t kMaxOutboundBacklog = 256 * 1024;
    constexpr int kConnectionTimeoutMs = 1000;
    constexpr size_t kMaxAudioRequestSize = 4096;
    constexpr int kAudioFreshnessMs = 250;
    // Long enough for any configured animation to finish; a compositor that never settles still answers.
    constexpr int kFrameWaitTimeoutMs = 30000;

    nlohmann::json themeEvent() {
      const auto& current = config();
      const auto& colors = current.colors;
      return nlohmann::json{
          {"event", "theme"},
          {"data",
           {
               {"background", rgbaHex(colors.background)},
               {"text_primary", rgbaHex(colors.textPrimary)},
               {"text_muted", rgbaHex(colors.textMuted)},
               {"accent_primary", rgbaHex(colors.accentPrimary)},
               {"accent_secondary", rgbaHex(colors.accentSecondary)},
               {"warning", rgbaHex(colors.warning)},
               {"error", rgbaHex(colors.error)},
               {"insert_hint", rgbaHex(insertHintColor(colors))},
               {"backdrop", rgbaHex(colors.backdrop)},
               {"shadow", rgbaHex(colors.shadow)},
               {"border",
                {
                    {"focused", rgbaHex(colors.border.focused)},
                    {"unfocused", rgbaHex(colors.border.unfocused)},
                    {"outer", rgbaHex(colors.border.outer)},
                }},
               {"overview",
                {
                    {"background_tint", rgbaHex(colors.overview.backgroundTint)},
                    {"workspace_background", rgbaHex(colors.overview.workspaceBackground)},
                    {"badge", rgbaHex(colors.overview.badge)},
                }},
               {"corner_radius", current.appearance.cornerRadius},
           }},
      };
    }

    nlohmann::json overviewEvent(Server& server) {
      const Overview* overview = server.overview();
      nlohmann::json data{{"open", overview != nullptr && overview->interactive()}};
      if (overview != nullptr && overview->fingerProgress().has_value()) {
        data["gesture_progress"] = *overview->fingerProgress();
      }
      return nlohmann::json{{"event", "overview"}, {"data", std::move(data)}};
    }

    // Include absence so subscribers can discard their last layout on keyboard removal.
    nlohmann::json keyboardLayoutEvent(Server& server) {
      const auto state = server.keyboards().layoutState();
      if (!state.has_value()) {
        return nlohmann::json{
            {"event", "keyboard_layout"},
            {"data", {{"available", false}, {"names", nlohmann::json::array()}, {"current_index", -1}}},
        };
      }
      return nlohmann::json{
          {"event", "keyboard_layout"},
          {"data", {{"available", true}, {"names", state->names}, {"current_index", state->currentIndex}}},
      };
    }

    nlohmann::json windowsEvent(Server& server) {
      // Reuses the command handler so the event payload can never diverge from
      // what `andromeda windows` reports.
      return nlohmann::json{{"event", "windows"}, {"data", IpcCommands::windows(server, {}).at("ok")}};
    }

    nlohmann::json workspacesEvent(Server& server) {
      // Same reuse as windowsEvent: the event and `andromeda workspaces` are the one payload, including the effective
      // layout mode of every workspace, which no Wayland protocol carries.
      return nlohmann::json{{"event", "workspaces"}, {"data", IpcCommands::workspaces(server, {}).at("ok")}};
    }

    nlohmann::json submapEvent(Server& server) {
      return nlohmann::json{{"event", "submap"}, {"data", IpcCommands::submap(server, {}).at("ok")}};
    }

    nlohmann::json layersEvent(Server& server) {
      return nlohmann::json{{"event", "layers"}, {"data", IpcCommands::layers(server, {}).at("ok")}};
    }

    nlohmann::json outputsEvent(Server& server) {
      return nlohmann::json{{"event", "outputs"}, {"data", IpcCommands::outputs(server, {}).at("ok")}};
    }

    nlohmann::json workspaceSlideEvent(const WorkspaceGroup& group, double nowMsec) {
      const WorkspaceGroup::SlideReport report = group.slideReport();
      nlohmann::json data{
          {"output", group.output()->wlr()->name},
          {"phase", report.phase},
          {"time_ms", nowMsec},
          {"from", report.from != nullptr ? report.from->id() : ""},
          {"to", report.to != nullptr ? report.to->id() : ""},
          {"progress", report.progress},
      };
      if (report.from != nullptr && report.to != nullptr) {
        const auto from = static_cast<double>(report.from->index());
        const auto to = static_cast<double>(report.to->index());
        // 1-based like the workspaces event's index.
        data["position"] = from + 1.0 + report.progress * (to - from);
      }
      return nlohmann::json{{"event", "workspace_slide"}, {"data", std::move(data)}};
    }

    nlohmann::json screenCastEvent(Server& server) {
      const ScreenCastCommand& command = server.screenCastCommand();
      nlohmann::json data{{"serial", command.serial}};
      switch (command.kind) {
      case ScreenCastCommandKind::Clear:
        data["kind"] = "clear";
        break;
      case ScreenCastCommandKind::SetOutput:
        data["kind"] = "output";
        data["output"] = command.value;
        break;
      case ScreenCastCommandKind::SetWindow:
        data["kind"] = "window";
        data["identifier"] = command.value;
        break;
      case ScreenCastCommandKind::FollowWindow:
        data["kind"] = "follow_window";
        break;
      case ScreenCastCommandKind::FollowOutput:
        data["kind"] = "follow_output";
        break;
      case ScreenCastCommandKind::FollowStop:
        data["kind"] = "follow_stop";
        break;
      }
      return nlohmann::json{{"event", "screencast"}, {"data", std::move(data)}};
    }

    // Names the client behind a connection: an fd number alone cannot be traced after the eviction closes it.
    std::string peerName(pid_t pid) {
      std::string comm;
      std::ifstream(std::format("/proc/{}/comm", pid)) >> comm;
      return std::format("{} (pid {})", comm.empty() ? "?" : comm, pid);
    }
  } // namespace

  Ipc::Ipc(Server& server, const std::string& waylandSocketName) : m_server(&server) {
    const std::string runtimeDir = xdg::runtimeDir();
    if (runtimeDir.empty()) {
      kLog.error("XDG_RUNTIME_DIR not set, IPC socket disabled");
      return;
    }
    m_acceptRest = wl_event_loop_add_timer(wl_display_get_event_loop(server.display()), onAcceptRested, this);
    if (m_acceptRest == nullptr) {
      kLog.error("failed to create the IPC accept timer, IPC socket disabled");
      return;
    }
    m_socketPath = runtimeDir + "/andromeda-" + waylandSocketName + ".sock";

    m_listenFd = ipc::listenUnix(m_socketPath, SOCK_STREAM | SOCK_NONBLOCK, 4, S_IRUSR | S_IWUSR, ipc::Stale::Replace)
                     .release();
    if (m_listenFd < 0) {
      kLog.error("IPC socket {}: {}", m_socketPath, std::strerror(errno));
      return;
    }

    m_eventSource = wl_event_loop_add_fd(
        wl_display_get_event_loop(server.display()), m_listenFd, WL_EVENT_READABLE, onListenReadable, this
    );
    if (m_eventSource == nullptr) {
      kLog.error("failed to register IPC event source");
      close(m_listenFd);
      m_listenFd = -1;
      unlink(m_socketPath.c_str());
      return;
    }

    kLog.info("IPC listening on {}", m_socketPath);
  }

  bool Ipc::rebind() {
    if (m_socketPath.empty()) {
      return false;
    }
    const int fd =
        ipc::listenUnix(m_socketPath, SOCK_STREAM | SOCK_NONBLOCK, 4, S_IRUSR | S_IWUSR, ipc::Stale::Keep).release();
    if (fd < 0) {
      kLog.error("IPC socket {}: {}", m_socketPath, std::strerror(errno));
      return false;
    }
    wl_event_source* source =
        wl_event_loop_add_fd(wl_display_get_event_loop(m_server->display()), fd, WL_EVENT_READABLE, onListenReadable, this);
    if (source == nullptr) {
      close(fd);
      unlink(m_socketPath.c_str());
      return false;
    }
    if (m_eventSource != nullptr) {
      wl_event_source_remove(m_eventSource);
    }
    if (m_listenFd >= 0) {
      close(m_listenFd);
    }
    m_listenFd = fd;
    m_eventSource = source;
    return true;
  }

  Ipc::~Ipc() {
    if (m_renderSettleKick) {
      fx_renderer_cancel_kick(m_server->renderer(), onRenderSettleKick, this);
    }
    if (m_settleRecheck != nullptr) {
      wl_event_source_remove(m_settleRecheck);
      m_settleRecheck = nullptr;
    }
    if (m_eventSource != nullptr) {
      wl_event_source_remove(m_eventSource);
      m_eventSource = nullptr;
    }
    if (m_acceptRest != nullptr) {
      wl_event_source_remove(m_acceptRest);
      m_acceptRest = nullptr;
    }
    if (m_listenFd >= 0) {
      close(m_listenFd);
      m_listenFd = -1;
    }
    for (const auto& connection : m_connections) {
      closeConnection(*connection);
    }
    m_connections.clear();
    if (!m_socketPath.empty()) {
      unlink(m_socketPath.c_str());
    }
  }

  int Ipc::onListenReadable(int /*fd*/, uint32_t /*mask*/, void* data) {
    static_cast<Ipc*>(data)->acceptConnections();
    return 0;
  }

  int Ipc::onAcceptRested(void* data) {
    wl_event_source_fd_update(static_cast<Ipc*>(data)->m_eventSource, WL_EVENT_READABLE);
    return 0;
  }

  void Ipc::dropAudioOwner() {
    m_audio = nullptr;
    m_server->effects().setAudio({});
  }

  void Ipc::acceptConnections() {
    while (true) {
      auto peer = ipc::acceptPeer(m_listenFd, SOCK_NONBLOCK);
      if (peer) {
        auto slot = m_slots.acquire();
        if (!slot) {
          kLog.warn("refused an IPC connection from pid {}: {} clients connected", peer->pid, m_slots.used());
          continue;
        }
        addConnection(peer->conn.release(), peer->pid, std::move(*slot));
        continue;
      }
      if (errno == EINTR) {
        continue;
      }
      if (errno == EACCES) {
        kLog.warn("refused an IPC connection from another user or a peer without a pidfd");
        continue;
      }
      if (errno != EAGAIN && errno != EWOULDBLOCK) {
        const int error = errno;
        kLog.warn("failed to accept IPC connection: {}", strerror(error));
        if (ipc::acceptShortage(error)
            && wl_event_source_timer_update(m_acceptRest, static_cast<int>(ipc::kAcceptRest.count())) == 0) {
          wl_event_source_fd_update(m_eventSource, 0);
        }
      }
      return;
    }
  }

  void Ipc::addConnection(int clientFd, pid_t pid, ipc::ClientSlots::Slot slot) {
    auto connection = std::make_unique<Connection>();
    connection->owner = this;
    connection->fd = clientFd;
    connection->pid = pid;
    connection->slot = std::move(slot);

    wl_event_loop* loop = wl_display_get_event_loop(m_server->display());
    connection->fdSource = wl_event_loop_add_fd(loop, clientFd, WL_EVENT_READABLE, onConnectionEvent, connection.get());
    connection->deadline = wl_event_loop_add_timer(loop, onConnectionTimeout, connection.get());
    if (connection->fdSource == nullptr
        || connection->deadline == nullptr
        || wl_event_source_timer_update(connection->deadline, kConnectionTimeoutMs) < 0) {
      kLog.warn("failed to register IPC connection");
      closeConnection(*connection);
      return;
    }
    m_connections.push_back(std::move(connection));
  }

  int Ipc::onConnectionEvent(int /*fd*/, uint32_t mask, void* data) {
    auto* connection = static_cast<Connection*>(data);
    Ipc* owner = connection->owner;
    // Nothing is read during a wait, so a client that left has to go here: its hangup wakes the loop on every turn. A
    // client that only closed its sending half reports none and still gets its reply.
    if ((mask & WL_EVENT_ERROR) != 0
        || ((mask & WL_EVENT_HANGUP) != 0 && connection->frameWait != FrameWait::None)) {
      owner->removeConnection(connection);
      return 0;
    }

    bool keep = true;
    bool mayRead = (mask & (WL_EVENT_READABLE | WL_EVENT_HANGUP)) != 0;
    while (keep) {
      if (!connection->responding) {
        const bool bufferedRequest = connection->input.hasLine();
        if ((!mayRead && !bufferedRequest) || connection->frameWait != FrameWait::None) {
          break;
        }
        keep = owner->readRequest(*connection);
        mayRead = false;
      }
      if (keep && connection->responding) {
        keep = owner->writeResponse(*connection);
      }
      if (!keep || connection->responding || !connection->input.hasLine()) {
        break;
      }
    }
    if (!keep) {
      owner->removeConnection(connection);
    }
    return 0;
  }

  bool Ipc::readRequest(Connection& connection) {
    while (true) {
      if (auto line = connection.input.nextLine()) {
        answerRequest(connection, *line);
        return true;
      }
      const size_t size = connection.input.readFrom(connection.fd);
      if (&connection == m_audio && connection.input.buffered() > kMaxAudioRequestSize) {
        return false;
      }
      if (size > 0) {
        continue;
      }
      switch (connection.input.state()) {
        case ipc::LineReader::State::Reading:
          return true;
        case ipc::LineReader::State::TooLong:
          prepareResponse(connection, R"({"err":"request too long"})");
          return true;
        case ipc::LineReader::State::Closed: {
          // A last request may end with end of file instead of '\n'.
          const std::string rest = connection.input.takeRest();
          if (rest.empty()) {
            return false;
          }
          answerRequest(connection, rest);
          return true;
        }
      }
      return false;
    }
  }

  void Ipc::answerRequest(Connection& connection, const std::string& line) {
    const uint64_t configuredBefore = m_server->configuredRequests();
    std::optional<std::string> response = handleRequest(connection, line);
    if (!response.has_value()) {
      return;
    }
    // A reply to a request that changed an output reports the applied state: it waits for the configured commit.
    if (m_server->configuredRequests() != configuredBefore && m_server->configuredWorkPending()) {
      beginFrameWait(connection, FrameWait::Configured, std::move(*response));
      return;
    }
    prepareResponse(connection, std::move(*response));
  }

  void Ipc::prepareResponse(Connection& connection, std::string response) {
    // A subscriber may still be writing broadcast lines; the reply follows them instead of replacing them.
    if (!connection.responding) {
      connection.output.clear();
      connection.writeOffset = 0;
    }
    connection.output += response;
    connection.output += '\n';
    connection.responding = true;
  }

  bool Ipc::writeResponse(Connection& connection) {
    while (connection.writeOffset < connection.output.size()) {
      const ssize_t size = send(
          connection.fd, connection.output.data() + connection.writeOffset,
          connection.output.size() - connection.writeOffset, MSG_NOSIGNAL
      );
      if (size > 0) {
        connection.writeOffset += static_cast<size_t>(size);
        continue;
      }
      if (size < 0 && errno == EINTR) {
        continue;
      }
      if (size < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return wl_event_source_fd_update(connection.fdSource, WL_EVENT_WRITABLE) >= 0;
      }
      return false;
    }
    if (connection.subscribedEvents != 0 || &connection == m_audio) {
      connection.output.clear();
      connection.writeOffset = 0;
      connection.responding = false;
      // A subscriber that drained a broadcast during a wait still reads nothing until the wait ends.
      const uint32_t mask = connection.frameWait == FrameWait::None ? WL_EVENT_READABLE : 0;
      return wl_event_source_fd_update(connection.fdSource, mask) >= 0;
    }
    return false;
  }

  int Ipc::onConnectionTimeout(void* data) {
    auto* connection = static_cast<Connection*>(data);
    if (connection->frameWait != FrameWait::None) {
      const FrameWait wait = connection->frameWait;
      const std::string what = wait == FrameWait::Settled ? "not settled"
          : wait == FrameWait::Configured                 ? "output configuration not applied"
          : wait == FrameWait::Job                        ? "state save not finished"
                                                          : "no frame drawn";
      const int timeoutMs = waitTimeoutMs(wait);
      connection->owner->finishFrameWait(
          *connection, jsonText({{"err", what + " within " + std::to_string(timeoutMs / 1000) + "s"}})
      );
      return 0;
    }
    connection->owner->removeConnection(connection);
    return 0;
  }

  int Ipc::waitTimeoutMs(FrameWait wait) {
    return wait == FrameWait::Configured ? kConfiguredWaitTimeoutMs
        : wait == FrameWait::Job         ? kSaveWaitTimeoutMs
                                         : kFrameWaitTimeoutMs;
  }

  void Ipc::beginFrameWait(Connection& connection, FrameWait wait, std::string reply) {
    connection.frameWait = wait;
    connection.waitReply = std::move(reply);
    connection.waitOutputs.clear();
    // Nothing more is read from a waiting connection, and a client that half-closes must not end the wait. A
    // subscriber still writes the broadcast lines its request may have queued.
    wl_event_source_fd_update(connection.fdSource, connection.responding ? WL_EVENT_WRITABLE : 0);
    if (connection.deadline != nullptr) {
      wl_event_source_timer_update(connection.deadline, waitTimeoutMs(wait));
    }
    if (wait == FrameWait::Configured || wait == FrameWait::Job) {
      return;
    }
    connection.waitStartedNs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
    );
    for (const auto& output : m_server->outputs()) {
      if (output->wlr()->enabled) {
        connection.waitOutputs.emplace_back(output->wlr()->name);
        // An idle output draws no frame on its own, and the reply waits for one from each.
        output->requestFrame();
      }
    }
    if (connection.waitOutputs.empty() && (wait == FrameWait::Drawn || (m_server->settled() && renderSettled()))) {
      finishFrameWait(connection, std::move(connection.waitReply));
    }
  }

  void Ipc::finishFrameWait(Connection& connection, std::string response) {
#ifdef ANDROMEDA_TEST_IPC
    if (connection.frameWait == FrameWait::Settled) {
      // A check reads the log next; its lines are written on another thread.
      flushLogs();
    }
#endif
    connection.frameWait = FrameWait::None;
    connection.waitOutputs.clear();
    connection.waitReply.clear();
    prepareResponse(connection, std::move(response));
    if (connection.subscribedEvents != 0 && connection.deadline != nullptr) {
      // A subscriber's deadline runs only during a wait; armed, it would close the connection.
      wl_event_source_timer_update(connection.deadline, 0);
    }
    // Callers may still hold the connection, so a failed update is left to the deadline to clean up.
    static_cast<void>(wl_event_source_fd_update(connection.fdSource, WL_EVENT_WRITABLE));
  }

  void Ipc::notifyOutputFrame(const Output& output) {
    std::vector<Connection*> ready;
    std::vector<Connection*> stuck;
    for (const auto& connection : m_connections) {
      if (connection->frameWait != FrameWait::Drawn && connection->frameWait != FrameWait::Settled) {
        continue;
      }
      // A frame the render thread already held when the wait began shows the state before it.
      const bool drewSince = output.lastFrameNs() > connection->waitStartedNs;
      // Outputs destroyed during the wait never draw again.
      std::erase_if(connection->waitOutputs, [this, &output, drewSince](const std::string& name) {
        return (drewSince && name == output.wlr()->name)
            || std::ranges::none_of(m_server->outputs(), [&name](const auto& candidate) {
                 return candidate->wlr()->enabled && name == candidate->wlr()->name;
               });
      });
#ifdef ANDROMEDA_TEST_IPC
      // A frozen animation never ends, so the wait would only time out.
      if (connection->frameWait == FrameWait::Settled
          && m_server->animationLoop().frozen()
          && m_server->animationLoop().active()) {
        stuck.push_back(connection.get());
        continue;
      }
#endif
      if (connection->waitOutputs.empty()
          && (connection->frameWait == FrameWait::Drawn || (m_server->settled() && renderSettled()))) {
        ready.push_back(connection.get());
      }
    }
    for (Connection* connection : ready) {
      finishFrameWait(*connection, std::move(connection->waitReply));
    }
    for (Connection* connection : stuck) {
      finishFrameWait(
          *connection, R"({"err":"an animation is running on the frozen animation clock; clock-advance past it first"})"
      );
    }
  }

  void Ipc::notifyConfiguredWork() {
    if (m_server->configuredWorkPending()) {
      return;
    }
    std::vector<Connection*> ready;
    for (const auto& connection : m_connections) {
      if (connection->frameWait == FrameWait::Configured) {
        ready.push_back(connection.get());
      }
    }
    for (Connection* connection : ready) {
      finishFrameWait(*connection, std::move(connection->waitReply));
    }
    // Settle waits for configured work as well.
    notifySettleInputCleared();
  }

  void Ipc::notifyViewCommitted() {
    std::vector<Connection*> ready;
    for (const auto& connection : m_connections) {
      if (connection->frameWait == FrameWait::Settled && connection->waitOutputs.empty()) {
        ready.push_back(connection.get());
      }
    }
    if (ready.empty() || !m_server->settled() || !renderSettled()) {
      return;
    }
    for (Connection* connection : ready) {
      finishFrameWait(*connection, std::move(connection->waitReply));
    }
  }

  void Ipc::notifySettleInputCleared() {
    if (m_settleRecheck != nullptr || std::ranges::none_of(m_connections, [](const auto& connection) {
          return connection->frameWait == FrameWait::Settled;
        })) {
      return;
    }
    m_settleRecheck = wl_event_loop_add_idle(wl_display_get_event_loop(m_server->display()), onSettleRecheck, this);
  }

  bool Ipc::renderSettled() {
    wlr_renderer* renderer = m_server->renderer();
    if (!fx_renderer_work_pending(renderer)) {
      return true;
    }
    if (!m_renderSettleKick) {
      m_renderSettleKick = true;
      fx_renderer_kick(renderer, onRenderSettleKick, this);
    }
    return false;
  }

  void Ipc::onRenderSettleKick(void* data, bool /*ok*/) {
    auto* ipc = static_cast<Ipc*>(data);
    ipc->m_renderSettleKick = false;
    ipc->notifySettleInputCleared();
  }

  void Ipc::onSettleRecheck(void* data) {
    auto* ipc = static_cast<Ipc*>(data);
    ipc->m_settleRecheck = nullptr;
    ipc->notifyViewCommitted();
  }

  void Ipc::removeConnection(Connection* connection) {
    const auto entry = std::ranges::find_if(m_connections, [connection](const auto& candidate) {
      return candidate.get() == connection;
    });
    if (entry == m_connections.end()) {
      return;
    }
    if (connection == m_audio) {
      dropAudioOwner();
    }
    closeConnection(**entry);
    m_connections.erase(entry);
    refreshScreenCastActive();
  }

  void Ipc::refreshScreenCastActive() {
    m_server->setScreenCastActive(std::ranges::any_of(m_connections, [](const auto& connection) {
      return connection->screenCastActive;
    }));
  }

  void Ipc::closeConnection(Connection& connection) {
    if (connection.fdSource != nullptr) {
      wl_event_source_remove(connection.fdSource);
      connection.fdSource = nullptr;
    }
    if (connection.deadline != nullptr) {
      wl_event_source_remove(connection.deadline);
      connection.deadline = nullptr;
    }
    if (connection.fd >= 0) {
      close(connection.fd);
      connection.fd = -1;
    }
  }

  std::optional<std::string> Ipc::handleRequest(Connection& connection, std::string_view line) {
    auto req = nlohmann::json::parse(line, nullptr, false);
    if (&connection == m_audio || (req.is_object() && req.contains("cmd") && req["cmd"] == "effect-audio")) {
      return dispatchRequest(connection, req, line.size() + 1);
    }
    std::string launchToken;
    if (req.is_object()) {
      if (const auto token = req.find("launch_token"); token != req.end()) {
        if (!token->is_string()) {
          return R"({"err":"malformed request"})";
        }
        launchToken = token->get<std::string>();
        req.erase(token);
      }
    }
    // Resolve positional action arguments before token cleanup can prune and renumber their workspace inventory.
    auto response = dispatchRequest(connection, req, line.size() + 1);
    if (!launchToken.empty()) {
      m_server->completeIpcLaunch(launchToken, connection.pid);
    }
    return response;
  }

  std::optional<std::string>
  Ipc::dispatchRequest(Connection& connection, const nlohmann::json& req, size_t requestSize) {
    if (&connection == m_audio || (req.is_object() && req.contains("cmd") && req["cmd"] == "effect-audio")) {
      const auto audio = IpcCommands::parseAudioSpectrum(req);
      const char* error = nullptr;
      if (!audio) {
        error = R"({"err":"malformed audio request"})";
      } else if (requestSize > kMaxAudioRequestSize) {
        error = R"({"err":"audio request too long"})";
      } else if (connection.input.buffered() != 0) {
        error = R"({"err":"audio request sent before the previous reply"})";
      } else if (connection.subscribedEvents != 0 || connection.screenCastActive) {
        error = R"({"err":"audio not allowed on this connection"})";
      } else if (m_server->sessionLocked() || !outputFrameAllowed(m_server->stopping(), m_server->session())) {
        error = R"({"err":"audio unavailable while the session is locked or inactive"})";
      }
      if (error != nullptr) {
        if (&connection == m_audio) {
          // writeResponse keeps only the owner open, so dropping ownership closes this connection after the reply.
          dropAudioOwner();
        }
        return error;
      }
      if (m_audio != nullptr && m_audio != &connection) {
        return R"({"err":"audio producer already connected"})";
      }
      m_audio = &connection;
      m_server->effects().setAudio(*audio);
      if (wl_event_source_timer_update(connection.deadline, kAudioFreshnessMs) < 0) {
        dropAudioOwner();
        return R"({"err":"audio feed could not start"})";
      }
      return R"({"ok":true})";
    }
    if (Cursor* cursor = m_server->cursor(); cursor != nullptr) {
      cursor->flushMotion();
    }
    if (req.is_discarded() || !req.is_object() || !req.contains("cmd") || !req["cmd"].is_string()) {
      return R"({"err":"malformed request"})";
    }
    const std::string cmd = req["cmd"].get<std::string>();
    if (cmd == "screencast-session") {
      const auto active = req.find("active");
      if (active == req.end() || !active->is_boolean()) {
        return R"({"err":"malformed request"})";
      }
      connection.screenCastActive = active->get<bool>();
      refreshScreenCastActive();
      return R"({"ok":null})";
    }
    if (cmd == "subscribe") {
      if (!req.contains("events") || !req["events"].is_array() || req["events"].empty()) {
        return R"({"err":"malformed request"})";
      }
      uint16_t requested = 0;
      for (const auto& event : req["events"]) {
        if (!event.is_string()) {
          return R"({"err":"malformed request"})";
        }
        const auto& name = event.get_ref<const std::string&>();
        bool matched = false;
        for (size_t bit = 0; bit < Ipc::kEventCount; ++bit) {
          if (name == Ipc::kEventNames[bit]) {
            requested |= static_cast<uint16_t>(1U << bit);
            matched = true;
            break;
          }
        }
        if (!matched) {
          return jsonText({{"err", "unknown subscription event: " + name}});
        }
      }
      connection.subscribedEvents |= requested;
      // Disarmed rather than removed: a later waiting command arms it, so its wait still times out.
      if (connection.deadline != nullptr) {
        wl_event_source_timer_update(connection.deadline, 0);
      }
      // Initial-state lines in a fixed order, including keyboard absence; workspace_slide streams only during a slide.
      std::string response;
      auto append = [&response](const nlohmann::json& event) {
        if (!response.empty()) {
          response += '\n';
        }
        response += jsonText(event);
      };
      if ((requested & Ipc::kEventTheme) != 0) {
        append(themeEvent());
      }
      if ((requested & Ipc::kEventOverview) != 0) {
        append(overviewEvent(*m_server));
      }
      if ((requested & Ipc::kEventKeyboardLayout) != 0) {
        append(keyboardLayoutEvent(*m_server));
      }
      if ((requested & Ipc::kEventWindows) != 0) {
        append(windowsEvent(*m_server));
      }
      if ((requested & Ipc::kEventWorkspaces) != 0) {
        append(workspacesEvent(*m_server));
      }
      if ((requested & Ipc::kEventSubmap) != 0) {
        append(submapEvent(*m_server));
      }
      if ((requested & Ipc::kEventScreenCast) != 0) {
        append(screenCastEvent(*m_server));
      }
      if ((requested & Ipc::kEventLayers) != 0) {
        append(layersEvent(*m_server));
      }
      if ((requested & Ipc::kEventOutputs) != 0) {
        append(outputsEvent(*m_server));
      }
      return response;
    }
#ifdef ANDROMEDA_TEST_IPC
    if (cmd == "settle") {
      beginFrameWait(connection, FrameWait::Settled, jsonText(IpcCommands::settle(*m_server, {})));
      return std::nullopt;
    }
    if (cmd == "clock-advance") {
      if (!req.contains("arg") || !req["arg"].is_string()) {
        return R"({"err":"malformed request"})";
      }
      const auto& arg = req["arg"].get_ref<const std::string&>();
      uint64_t ms = 0;
      const auto [end, error] = std::from_chars(arg.data(), arg.data() + arg.size(), ms);
      if (error != std::errc{} || end != arg.data() + arg.size() || ms == 0) {
        return jsonText({{"err", "clock-advance needs a positive number of milliseconds, got '" + arg + "'"}});
      }
      if (!m_server->advanceAnimationClock(ms)) {
        return R"({"err":"the animation clock is not frozen"})";
      }
      beginFrameWait(connection, FrameWait::Drawn, jsonText(IpcCommands::clockAdvance(*m_server, arg)));
      return std::nullopt;
    }
    if (cmd == "blur-composite-split") {
      if (!req.contains("arg") || !req["arg"].is_string()) {
        return R"({"err":"malformed request"})";
      }
      nlohmann::json reply = IpcCommands::blurCompositeSplit(*m_server, req["arg"].get_ref<const std::string&>());
      if (reply.contains("err")) {
        return jsonText(reply);
      }
      // A frozen animation still holds its frame, so a check can compare both composites at one instant.
      beginFrameWait(connection, FrameWait::Drawn, jsonText(reply));
      return std::nullopt;
    }
#endif
    const IpcCommandSpec* spec = findIpcCommand(cmd);
    if (spec == nullptr) {
      return jsonText({{"err", "unknown command: " + cmd}});
    }
    std::string arg;
    if (spec->takesArg) {
      if (!req.contains("arg") || !req["arg"].is_string()) {
        return R"({"err":"malformed request"})";
      }
      arg = req["arg"].get<std::string>();
    }
    if (const auto* deferred = std::get_if<IpcDeferredHandler>(&spec->handle)) {
      // The wait starts first: a handler may answer before it returns.
      beginFrameWait(connection, FrameWait::Job, {});
      const uint64_t seq = connection.jobSeq = ++m_nextJob;
      (*deferred)(
          *m_server, arg,
          [this, alive = std::weak_ptr<int>(m_alive), target = &connection, seq](const nlohmann::json& reply) {
            if (alive.expired()) {
              return;
            }
            const auto entry = std::ranges::find_if(m_connections, [&](const auto& candidate) {
              return candidate.get() == target && candidate->frameWait == FrameWait::Job && candidate->jobSeq == seq;
            });
            if (entry != m_connections.end()) {
              finishFrameWait(**entry, jsonText(reply));
            }
          }
      );
      return std::nullopt;
    }
    return jsonText(std::get<IpcHandler>(spec->handle)(*m_server, arg));
  }

  void Ipc::broadcastEvent(uint16_t event, const nlohmann::json& payload) {
    std::string update = jsonText(payload) + '\n';
    // Coalescing bounds how often a family is rebuilt; this bounds what leaves the compositor. An arrange that ends
    // where it started, or a window field the payload does not carry, produces the same bytes as last time and is
    // dropped here instead of waking every subscriber's JSON parser.
    std::string& last = m_lastBroadcast.at(static_cast<size_t>(std::countr_zero(event)));
    if (last == update) {
      return;
    }
    last = update;
    std::vector<Connection*> evicted;
    for (const auto& connection : m_connections) {
      if ((connection->subscribedEvents & event) == 0) {
        continue;
      }
      if (connection->responding) {
        // output keeps everything written so far; only the undrained tail counts against the cap.
        const size_t backlog = connection->output.size() - connection->writeOffset;
        if (backlog + update.size() > kMaxOutboundBacklog) {
          kLog.warn(
              "subscriber {} stopped reading ({} bytes queued), disconnecting", peerName(connection->pid), backlog
          );
          evicted.push_back(connection.get());
          continue;
        }
        connection->output += update;
      } else {
        connection->output = update;
        connection->writeOffset = 0;
        connection->responding = true;
      }
      const uint32_t mask = connection->frameWait == FrameWait::None ? WL_EVENT_READABLE | WL_EVENT_WRITABLE
                                                                     : WL_EVENT_WRITABLE;
      wl_event_source_fd_update(connection->fdSource, mask);
    }
    for (Connection* connection : evicted) {
      removeConnection(connection);
    }
  }

  bool Ipc::hasSubscriber(uint16_t event) {
    for (const auto& connection : m_connections) {
      if ((connection->subscribedEvents & event) != 0) {
        return true;
      }
    }
    m_lastBroadcast.at(static_cast<size_t>(std::countr_zero(event))).clear();
    return false;
  }

  void Ipc::notifyThemeChanged() {
    if (hasSubscriber(kEventTheme)) {
      broadcastEvent(kEventTheme, themeEvent());
    }
  }

  void Ipc::notifyOverviewChanged() {
    if (hasSubscriber(kEventOverview)) {
      broadcastEvent(kEventOverview, overviewEvent(*m_server));
    }
  }

  void Ipc::notifyKeyboardLayoutChanged() {
    if (!hasSubscriber(kEventKeyboardLayout)) {
      return;
    }
    broadcastEvent(kEventKeyboardLayout, keyboardLayoutEvent(*m_server));
  }

  void Ipc::notifyWindowsChanged() {
    if (hasSubscriber(kEventWindows)) {
      broadcastEvent(kEventWindows, windowsEvent(*m_server));
    }
  }

  void Ipc::notifyWorkspacesChanged() {
    if (hasSubscriber(kEventWorkspaces)) {
      broadcastEvent(kEventWorkspaces, workspacesEvent(*m_server));
    }
  }

  void Ipc::notifySubmapChanged() {
    if (hasSubscriber(kEventSubmap)) {
      broadcastEvent(kEventSubmap, submapEvent(*m_server));
    }
  }

  void Ipc::notifyScreenCastChanged() {
    if (hasSubscriber(kEventScreenCast)) {
      broadcastEvent(kEventScreenCast, screenCastEvent(*m_server));
    }
  }

  void Ipc::notifyLayersChanged() {
    if (hasSubscriber(kEventLayers)) {
      broadcastEvent(kEventLayers, layersEvent(*m_server));
    }
  }

  void Ipc::notifyOutputsChanged() {
    if (hasSubscriber(kEventOutputs)) {
      broadcastEvent(kEventOutputs, outputsEvent(*m_server));
    }
  }

  void Ipc::notifyWorkspaceSlide(const WorkspaceGroup& group, double nowMsec) {
    if (hasSubscriber(kEventWorkspaceSlide)) {
      broadcastEvent(kEventWorkspaceSlide, workspaceSlideEvent(group, nowMsec));
    }
  }

} // namespace andromeda
