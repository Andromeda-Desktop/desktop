#include "launcher/dmenu_ipc.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "launcher/dmenu_socket_path.h"
#include "launcher/dmenu_stdin_provider.h"
#include "protocols/ipc_channel.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

  constexpr Logger kLog("dmenu");
  constexpr std::size_t kRecvChunk = 8192;
  // Each session holds its whole input until end of file.
  constexpr std::size_t kMaxSessions = 8;
  constexpr std::size_t kMaxInputBytes = 16 * 1024 * 1024;
  // An open may first ask the compositor for the focused output, which takes at most 250 ms.
  constexpr auto kOpenDeadline = std::chrono::seconds(1);

} // namespace

DmenuIpcService::DmenuIpcService() = default;

DmenuIpcService::~DmenuIpcService() {
  for (auto& session : m_sessions) {
    if (session->connFd >= 0) {
      ::close(session->connFd);
    }
  }
  if (m_listenFd >= 0) {
    ::close(m_listenFd);
  }
  if (!m_socketPath.empty()) {
    ::unlink(m_socketPath.c_str());
  }
}

bool DmenuIpcService::start() {
  const auto socketPath = andromeda::launcher::resolveDmenuSocketPath();
  m_socketPath = socketPath.path;
  if (m_socketPath.empty()) {
    kLog.warn("disabled: {}", socketPath.error);
    return false;
  }

  const int fd = ipc::listenUnix(m_socketPath, SOCK_STREAM | SOCK_NONBLOCK, 8, 0, ipc::Stale::Replace).release();
  if (fd < 0) {
    kLog.warn("disabled: {}: {}", m_socketPath, std::strerror(errno));
    return false;
  }

  m_listenFd = fd;
  kLog.info("listening on {}", m_socketPath);
  return true;
}

void DmenuIpcService::setLauncher(LauncherHooks hooks) { m_launcher = std::move(hooks); }

void DmenuIpcService::doAddPollFds(std::vector<pollfd>& fds) {
  if (m_listenFd >= 0) {
    // poll() passes over a negative descriptor; dispatch() counts on the entry.
    fds.push_back({.fd = m_acceptRest.active() ? -1 : m_listenFd, .events = POLLIN, .revents = 0});
  }
  for (auto& session : m_sessions) {
    if (session->receiving) {
      fds.push_back({.fd = session->connFd, .events = POLLIN, .revents = 0});
    } else if (session->sending) {
      fds.push_back({.fd = session->connFd, .events = POLLOUT, .revents = 0});
    }
  }
}

void DmenuIpcService::dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) {
  std::size_t idx = startIdx;
  if (m_listenFd >= 0 && idx < fds.size() && (fds[idx].revents & (POLLIN | POLLERR | POLLHUP)) != 0) {
    acceptConnections();
    ++idx;
  } else if (m_listenFd >= 0) {
    ++idx;
  }

  // Session fds were added in m_sessions order after the listen fd.
  std::vector<int> readyReadFds;
  std::vector<int> readyWriteFds;
  for (auto& session : m_sessions) {
    if (!session->receiving && !session->sending) {
      continue;
    }
    if (idx < fds.size() && fds[idx].revents != 0) {
      if (session->receiving) {
        readyReadFds.push_back(session->connFd);
      } else {
        readyWriteFds.push_back(session->connFd);
      }
    }
    ++idx;
  }

  for (const int connFd : readyReadFds) {
    const auto it = std::ranges::find_if(m_sessions, [connFd](const std::unique_ptr<Session>& session) {
      return session->connFd == connFd && session->receiving;
    });
    if (it != m_sessions.end()) {
      drainSession(**it);
    }
  }

  for (const int connFd : readyWriteFds) {
    const auto it = std::ranges::find_if(m_sessions, [connFd](const std::unique_ptr<Session>& session) {
      return session->connFd == connFd && session->sending;
    });
    if (it != m_sessions.end()) {
      flushSessionResponse(**it);
    }
  }
}

void DmenuIpcService::acceptConnections() {
  while (true) {
    auto peer = ipc::acceptPeer(m_listenFd, SOCK_NONBLOCK);
    if (!peer) {
      if (errno == EACCES) {
        kLog.warn("dmenu: refused a connection from another user or a peer without a pidfd");
        continue;
      }
      if (ipc::acceptShortage(errno)) {
        m_acceptRest.start(ipc::kAcceptRest, [] {});
      }
      break;
    }
    if (m_sessions.size() >= kMaxSessions) {
      kLog.warn("dmenu: refused pid {}: {} sessions open", peer->pid, m_sessions.size());
      continue;
    }
    auto session = std::make_unique<Session>();
    session->connFd = peer->conn.release();
    session->token = m_nextToken++;
    m_sessions.push_back(std::move(session));
  }
}

void DmenuIpcService::drainSession(Session& session) {
  char buf[kRecvChunk];
  for (;;) {
    const auto n = ::read(session.connFd, buf, sizeof(buf));
    if (n > 0) {
      session.buffer.append(buf, static_cast<std::size_t>(n));
      if (session.buffer.size() > kMaxInputBytes) {
        kLog.warn("dmenu: input over {} bytes; closing the session", kMaxInputBytes);
        discardSession(session.connFd);
        return;
      }
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      return;
    }
    // EOF (n == 0) or error: end of input.
    session.receiving = false;
    if (session.buffer.empty()) {
      discardSession(session.connFd);
    } else {
      finalizeSession(session);
    }
    return;
  }
}

void DmenuIpcService::flushSessionResponse(Session& session) {
  while (session.responseSent < session.response.size()) {
    const auto n = ::send(
        session.connFd, session.response.data() + session.responseSent, session.response.size() - session.responseSent,
        MSG_NOSIGNAL
    );
    if (n > 0) {
      session.responseSent += static_cast<std::size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      return;
    }
    discardSession(session.connFd);
    return;
  }

  discardSession(session.connFd);
}

void DmenuIpcService::finalizeSession(Session& session) {
  if (!m_launcher.addProvider || !m_launcher.setScopedProvider || !m_launcher.clearProvidersWithIdPrefix
      || !m_launcher.isOpen || !m_launcher.open) {
    discardSession(session.connFd);
    return;
  }
  // Only one dmenu session can drive the launcher at a time; don't disrupt an open one.
  if (m_launcher.isOpen()) {
    kLog.debug("rejecting session {}: launcher already open", session.token);
    discardSession(session.connFd);
    return;
  }

  const std::string& buf = session.buffer;
  std::vector<std::string> lines;
  std::string prompt;
  std::size_t begin;
  const auto nl = buf.find('\n');
  if (nl == std::string::npos) {
    // No header newline: treat the whole payload as candidates.
    begin = 0;
  } else {
    prompt = buf.substr(0, nl);
    if (!prompt.empty() && prompt.back() == '\r') {
      prompt.pop_back();
    }
    begin = nl + 1;
  }
  for (std::size_t i = begin; i <= buf.size(); ++i) {
    if (i < buf.size() && buf[i] != '\n') {
      continue;
    }
    std::size_t end = i;
    if (end > begin && buf[end - 1] == '\r') {
      --end;
    }
    if (end > begin) {
      lines.emplace_back(buf.substr(begin, end - begin));
    }
    begin = i + 1;
  }

  const std::string providerId = "dmenu.stdin." + std::to_string(session.token);
  session.providerId = providerId;
  const int connFd = session.connFd;

  auto provider = std::make_unique<DmenuStdinProvider>(
      std::move(lines), providerId,
      [this, connFd](std::optional<std::string> selection) { completeSession(connFd, std::move(selection)); }
  );
  m_launcher.addProvider(std::move(provider));
  m_launcher.setScopedProvider(providerId, prompt);
  // The panel says nothing when it cannot open (no usable screen): the client then gets its answer here.
  session.openCheck.start(kOpenDeadline, [this, connFd] {
    if (!m_launcher.isOpen || !m_launcher.isOpen()) {
      kLog.warn("dmenu: the launcher did not open; closing the session");
      completeSession(connFd, std::nullopt);
    }
  });
  m_launcher.open();
}

void DmenuIpcService::completeSession(int connFd, std::optional<std::string> selection) {
  const auto it =
      std::ranges::find_if(m_sessions, [connFd](const std::unique_ptr<Session>& s) { return s->connFd == connFd; });
  if (it == m_sessions.end()) {
    return;
  }

  if (selection.has_value()) {
    (*it)->response = *selection;
    (*it)->response += '\n';
    (*it)->responseSent = 0;
    (*it)->sending = true;
    flushSessionResponse(**it);
  } else {
    discardSession(connFd);
  }

  // The provider is being iterated by LauncherPanel during activate()/reset(); mutate
  // the panel after this event completes.
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    if (m_launcher.clearProvidersWithIdPrefix) {
      m_launcher.clearProvidersWithIdPrefix("dmenu.stdin.");
    }
    if (m_launcher.setScopedProvider) {
      m_launcher.setScopedProvider({}, {});
    }
  });
}

void DmenuIpcService::discardSession(int connFd) {
  const auto it =
      std::ranges::find_if(m_sessions, [connFd](const std::unique_ptr<Session>& s) { return s->connFd == connFd; });
  if (it == m_sessions.end()) {
    return;
  }
  ::close(connFd);
  m_sessions.erase(it);
}
