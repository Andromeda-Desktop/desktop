#include "agent/sessions.h"

#include "config/store.h"
#include "core/log.h"
#include "core/render_device.h"
#include "core/process.h"
#include "core/systemd_units.h"
#include "protocols/xdg_dirs.h"
#include "model/model_context.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "shell_link/client_trust.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <sys/syscall.h>
#include <unistd.h>
#include <utility>
#include <wayland-server-core.h>

namespace andromeda::agent {

  namespace {

    constexpr Logger kLog("agent");
    constexpr int kReadyMs = 10'000;
    constexpr int kEndMs = 3'000;
    constexpr std::string_view kReadyLine = "agent-session ready ";

    std::string displayName(std::uint32_t id) { return std::format("wayland-agent-{}", id); }

    // What a session leaves in the runtime directory when it is killed.
    std::vector<std::filesystem::path> runtimeFiles(std::uint32_t id) {
      const std::filesystem::path runtime = xdg::runtimeDir();
      const std::string display = displayName(id);
      return {
          runtime / display, runtime / (display + ".lock"), runtime / std::format("andromeda-{}.sock", display),
          runtime / std::format("andromeda-provider-{}.sock", display), runtime / std::format("andromeda-agent-{}", id)
      };
    }

    void closeFd(int& fd) {
      if (fd >= 0) {
        close(fd);
        fd = -1;
      }
    }

    void removeSource(wl_event_source*& source) {
      if (source != nullptr) {
        wl_event_source_remove(source);
        source = nullptr;
      }
    }

  } // namespace

  struct Sessions::Session {
    Sessions* owner = nullptr;
    std::uint32_t id = 0;
    SessionState state = SessionState::Starting;
    pid_t pid = -1;
    std::string unit; // empty: no systemd scope
    int pidfd = -1;
    int output = -1;
    int life = -1; // the session ends when this closes, so it never outlives this compositor
    std::string firstLine;
    wl_event_source* outputSource = nullptr;
    wl_event_source* exitSource = nullptr;
    wl_event_source* deadline = nullptr;
    Started started;

    Session() = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() {
      removeSource(outputSource);
      removeSource(exitSource);
      removeSource(deadline);
      closeFd(pidfd);
      closeFd(output);
      closeFd(life);
    }

    void signal(int number) const { (void)syscall(SYS_pidfd_send_signal, pidfd, number, nullptr, 0); }
    [[nodiscard]] SessionInfo info() const { return {.id = id, .state = state, .pid = pid, .display = displayName(id)}; }
  };

  Sessions::Sessions(const PolicyContext& context, SystemdUnits* units, const std::string& socketName)
      : m_context(context), m_units(units), m_socketName(socketName) {
    sweep();
  }

  Sessions::~Sessions() {
    while (!m_sessions.empty()) {
      m_sessions.back()->signal(SIGKILL);
      remove(*m_sessions.back());
    }
  }

  // Two compositors in different runtime directories can have the same socket name and share one user manager.
  std::string Sessions::scopeName() const {
    std::uint32_t directory = 2166136261U; // FNV-1a
    for (const char c : xdg::runtimeDir()) {
      directory = (directory ^ static_cast<unsigned char>(c)) * 16777619U;
    }
    return std::format("agent-{:08x}-{}", directory, m_socketName);
  }

  // A compositor that crashed left its sessions in their scopes, stopped ones too.
  void Sessions::sweep() {
    if (m_units != nullptr) {
      m_units->listUnits({std::format("app-andromeda-{}-*.scope", scopeName())}, [this](const std::string& unit) {
        const bool ours = std::ranges::any_of(m_sessions, [&](const auto& session) { return session->unit == unit; });
        if (!ours) {
          kLog.info("ending {}, left by an earlier compositor", unit);
          m_units->killUnit(unit);
        }
      });
    }
  }

  void Sessions::start(int width, int height, Started started) {
    if (m_sessions.size() >= kMost) {
      started(std::unexpected(std::format("{} agent sessions are open already", kMost)));
      return;
    }
    if (std::ranges::any_of(m_sessions, [](const auto& session) { return session->state == SessionState::Frozen; })) {
      started(std::unexpected("the user stopped the agents"));
      return;
    }
    // A socket that is there belongs to another compositor's session, or to one that was killed.
    std::uint32_t id = m_lastId + 1;
    while (std::filesystem::exists(runtimeFiles(id).front())) {
      ++id;
    }
    m_lastId = id;

    std::array<int, 2> output{-1, -1};
    std::array<int, 2> life{-1, -1};
    if (pipe2(output.data(), O_CLOEXEC) != 0 || pipe2(life.data(), O_CLOEXEC) != 0) {
      const std::string why = std::strerror(errno);
      for (int& fd : output) {
        closeFd(fd);
      }
      started(std::unexpected(why));
      return;
    }
    (void)fcntl(output[0], F_SETFL, O_NONBLOCK);

    const std::string idText = std::to_string(id);
    const std::string size = std::format("{}x{}", width, height);
    // A config named with -c is the session's too; the default lookup finds the others by itself.
    const ConfigStore& store = configStore();
    const std::string config =
        store.fileMissing() || store.isImplicitConfig(store.rootPath()) ? std::string() : store.rootPath().string();
    std::vector<char*> argv;
    for (const char* arg : {"andromeda", "--agent-session", idText.c_str(), "--agent-output", size.c_str()}) {
      argv.push_back(const_cast<char*>(arg));
    }
    if (!config.empty()) {
      argv.push_back(const_cast<char*>("-c"));
      argv.push_back(const_cast<char*>(config.c_str()));
    }
    for (const std::string& path : testBinaries()) {
      argv.push_back(const_cast<char*>("--trust-binary"));
      argv.push_back(const_cast<char*>(path.c_str()));
    }
    argv.push_back(nullptr);

    auto session = std::make_unique<Session>();
    session->owner = this;
    session->id = id;
    session->pid = m_context.requests.forkInOwnScope(
        scopeName(), "Andromeda agent session",
        [&] {
          if (dup2(life[0], STDIN_FILENO) < 0 || dup2(output[1], STDOUT_FILENO) < 0 || !closeChildFileDescriptors()) {
            _exit(127);
          }
          // This program even when an update replaced its file.
          execv("/proc/self/exe", argv.data());
        },
        &session->unit
    );
    const int forkError = errno;
    closeFd(output[1]);
    closeFd(life[0]);
    session->output = output[0];
    session->life = life[1];
    if (session->pid < 0) {
      started(std::unexpected(std::strerror(forkError)));
      return;
    }
    session->pidfd = static_cast<int>(syscall(SYS_pidfd_open, session->pid, 0));
    if (session->pidfd < 0) {
      started(std::unexpected("the agent session ended at once"));
      return;
    }
    wl_event_loop* loop = wl_display_get_event_loop(m_context.model.device.display());
    session->outputSource = wl_event_loop_add_fd(loop, session->output, WL_EVENT_READABLE, onOutput, session.get());
    session->exitSource = wl_event_loop_add_fd(loop, session->pidfd, WL_EVENT_READABLE, onExit, session.get());
    session->deadline = wl_event_loop_add_timer(loop, onDeadline, session.get());
    if (session->outputSource == nullptr || session->exitSource == nullptr || session->deadline == nullptr) {
      session->signal(SIGKILL);
      started(std::unexpected("out of memory"));
      return;
    }
    wl_event_source_timer_update(session->deadline, kReadyMs);
    session->started = std::move(started);
    kLog.info("agent session {} starts", id);
    m_sessions.push_back(std::move(session));
  }

  // Everything it prints is read, so it never blocks on a full pipe or dies of a closed one.
  int Sessions::onOutput(int fd, std::uint32_t /*mask*/, void* data) {
    auto* session = static_cast<Session*>(data);
    std::array<char, 1024> text{};
    const ssize_t count = read(fd, text.data(), text.size());
    if (count < 0 && (errno == EAGAIN || errno == EINTR)) {
      return 0;
    }
    if (count <= 0) {
      removeSource(session->outputSource);
      return 0;
    }
    if (session->state != SessionState::Starting) {
      return 0;
    }
    session->firstLine.append(text.data(), static_cast<std::size_t>(count));
    std::size_t end = 0;
    while ((end = session->firstLine.find('\n')) != std::string::npos) {
      const bool ready = session->firstLine.starts_with(kReadyLine);
      session->firstLine.erase(0, end + 1);
      if (ready) {
        session->firstLine.clear();
        session->owner->apply(*session, SessionEvent::Ready);
        return 0;
      }
    }
    return 0;
  }

  int Sessions::onExit(int /*fd*/, std::uint32_t /*mask*/, void* data) {
    auto* session = static_cast<Session*>(data);
    kLog.info("agent session {} ended while {}", session->id, stateName(session->state));
    session->owner->remove(*session);
    return 0;
  }

  int Sessions::onDeadline(void* data) {
    auto* session = static_cast<Session*>(data);
    if (session->state == SessionState::Starting) {
      kLog.warn("agent session {} was not ready in time", session->id);
      session->owner->apply(*session, SessionEvent::End);
    }
    session->signal(SIGKILL);
    return 0;
  }

  bool Sessions::apply(Session& session, SessionEvent event) {
    const std::optional<SessionState> next = advance(session.state, event);
    if (!next) {
      return false;
    }
    const SessionState before = std::exchange(session.state, *next);
    kLog.info("agent session {}: {} -> {}", session.id, stateName(before), stateName(*next));
    SystemdUnits* units = session.unit.empty() ? nullptr : m_units;
    switch (*next) {
    case SessionState::Starting:
      break;
    case SessionState::Running:
      wl_event_source_timer_update(session.deadline, 0);
      if (before == SessionState::Frozen) {
        if (units != nullptr) {
          units->setFrozen(session.unit, false);
        }
        session.signal(SIGCONT);
      } else if (Started started = std::exchange(session.started, nullptr)) {
        started(session.info());
      }
      break;
    case SessionState::Frozen:
      // The signal takes effect before this returns; systemd answers later and stops its apps too.
      session.signal(SIGSTOP);
      if (units != nullptr) {
        units->setFrozen(session.unit, true);
      }
      break;
    case SessionState::Ending:
      // A stopped process acts on nothing but SIGKILL, and must not run again to end.
      session.signal(before == SessionState::Frozen ? SIGKILL : SIGTERM);
      if (before == SessionState::Frozen && units != nullptr) {
        units->killUnit(session.unit);
      }
      wl_event_source_timer_update(session.deadline, kEndMs);
      break;
    }
    return true;
  }

  void Sessions::applyAll(SessionEvent event) {
    for (const auto& session : m_sessions) {
      (void)apply(*session, event);
    }
  }

  // Its apps lose their display with the process; the scope takes the ones that stay.
  void Sessions::remove(Session& session) {
    const auto it = std::ranges::find(m_sessions, &session, &std::unique_ptr<Session>::get);
    if (it == m_sessions.end()) {
      return;
    }
    const std::unique_ptr<Session> gone = std::move(*it);
    m_sessions.erase(it);
    if (SystemdUnits* units = m_units; units != nullptr && !gone->unit.empty()) {
      if (gone->state == SessionState::Frozen) {
        units->killUnit(gone->unit);
      } else {
        units->stopUnit(gone->unit);
      }
    }
    for (const std::filesystem::path& path : runtimeFiles(gone->id)) {
      std::error_code ignored;
      std::filesystem::remove_all(path, ignored);
    }
    if (gone->started) {
      gone->started(std::unexpected("the agent session ended before it was ready"));
    }
  }

  bool Sessions::end(std::uint32_t id) {
    const auto it = std::ranges::find_if(m_sessions, [id](const auto& session) { return session->id == id; });
    return it != m_sessions.end() && apply(**it, SessionEvent::End);
  }

  bool Sessions::resume(std::uint32_t id) {
    const auto it = std::ranges::find_if(m_sessions, [id](const auto& session) { return session->id == id; });
    return it != m_sessions.end() && apply(**it, SessionEvent::Resume);
  }

  bool Sessions::stopKey() {
    if (m_sessions.empty()) {
      return false;
    }
    std::vector<SessionState> states;
    states.reserve(m_sessions.size());
    for (const auto& session : m_sessions) {
      states.push_back(session->state);
    }
    applyAll(stopKeyEvent(states));
    return true;
  }

  std::vector<SessionInfo> Sessions::list() const {
    std::vector<SessionInfo> infos;
    infos.reserve(m_sessions.size());
    for (const auto& session : m_sessions) {
      infos.push_back(session->info());
    }
    return infos;
  }

} // namespace andromeda::agent
