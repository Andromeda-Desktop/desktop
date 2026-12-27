#include "workspace_watcher.h"
#include "core/sys/sys.h"

#include <algorithm>
#include <chrono>
#include <poll.h>
#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace term {

  WorkspaceWatcher::WorkspaceWatcher(Port port) : m_port(std::move(port)) {}

  WorkspaceWatcher::~WorkspaceWatcher() {
    m_puts.clear();
    m_port.disconnected = {}; // its receiver may be gone
    disconnect();
  }

  bool WorkspaceWatcher::connect() {
    if (m_fd >= 0) return true;
    // A unix connect to the listening (socket-activated) holder returns at once.
    m_fd = holder::connectSocket();
    if (m_fd < 0) return false;
    ::fcntl(m_fd, F_SETFL, ::fcntl(m_fd, F_GETFL) | O_NONBLOCK);
    send(holder::encodeWatch());
    return m_fd >= 0;
  }

  std::optional<std::uint32_t> WorkspaceWatcher::put(const holder::WorkspaceInfo& def,
                                                     PutDone done) {
    if (!connect()) return std::nullopt;
    const std::uint32_t req = m_nextReq++;
    m_puts.emplace(req, std::move(done));
    send(holder::encodePutWorkspace(req, def.id, def.name, def.root, def.symbol));
    if (m_fd < 0) return std::nullopt;
    return req;
  }

  void WorkspaceWatcher::setSession(std::uint64_t heldId, std::uint64_t workspace) {
    if (connect()) send(holder::encodeSetWorkspace(heldId, workspace));
  }

  void WorkspaceWatcher::close(std::uint64_t workspace) {
    if (connect()) send(holder::encodeCloseWorkspace(workspace));
  }

  const holder::Workspaces& WorkspaceWatcher::awaitTable() {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (connect() && !m_seq) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
      if (left <= 0) break;
      pollfd fd{.fd = m_fd, .events = static_cast<short>(POLLIN | (m_out.empty() ? 0 : POLLOUT)), .revents = 0};
      if (::poll(&fd, 1, static_cast<int>(left)) <= 0) continue;
      if ((fd.revents & POLLOUT) != 0) flush();
      if (m_fd >= 0 && (fd.revents & (POLLIN | POLLHUP | POLLERR)) != 0) read();
    }
    return m_table;
  }

  void WorkspaceWatcher::doAddPollFds(std::vector<pollfd>& fds) {
    if (m_fd < 0) return;
    fds.push_back({.fd = m_fd, .events = static_cast<short>(POLLIN | (m_out.empty() ? 0 : POLLOUT)), .revents = 0});
  }

  void WorkspaceWatcher::dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) {
    if (m_fd < 0 || startIdx >= fds.size() || fds[startIdx].fd != m_fd) return;
    const short revents = fds[startIdx].revents;
    if ((revents & POLLOUT) != 0) flush();
    if (m_fd >= 0 && (revents & (POLLIN | POLLHUP | POLLERR)) != 0) read();
  }

  void WorkspaceWatcher::send(std::vector<std::uint8_t> frame) {
    m_out.insert(m_out.end(), frame.begin(), frame.end());
    flush();
  }

  void WorkspaceWatcher::flush() {
    while (!m_out.empty()) {
      const ssize_t n = sys::sendNoSignal(m_fd, m_out.data(), m_out.size(), MSG_DONTWAIT);
      if (n > 0) {
        m_out.erase(m_out.begin(), m_out.begin() + n);
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return;
      } else {
        disconnect();
        return;
      }
    }
  }

  void WorkspaceWatcher::read() {
    std::vector<int> fds;
    long n;
    while ((n = holder::receive(m_fd, m_in, fds, true)) > 0) {}
    for (const int fd : fds) ::close(fd);
    bool broken = n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK);
    std::vector<holder::Message> msgs;
    std::size_t used = 0;
    for (;;) {
      std::optional<holder::Message> msg;
      const auto took = holder::decode(std::span(m_in).subspan(used), msg);
      if (!took) broken = true;
      if (!took || *took == 0) break;
      used += *took;
      msgs.push_back(std::move(*msg));
    }
    m_in.erase(m_in.begin(), m_in.begin() + static_cast<std::ptrdiff_t>(used));
    // After the buffer work: handling may send, and a failed send closes the connection.
    const int fd = m_fd;
    bool changed = false;
    for (holder::Message& msg : msgs) {
      if (m_fd != fd) break;
      if (auto* table = std::get_if<holder::Workspaces>(&msg); table != nullptr && (!m_seq || table->seq > *m_seq)) {
        const bool first = !m_seq;
        m_seq = table->seq;
        m_table = std::move(*table);
        changed = true;
        // An empty workspace in the first table is left over, unless this connection made it: a put that opened the
        // connection is answered before that table.
        if (first) {
          const auto ids = closeEmpty();
          if (m_fd == fd) m_port.reconnected(ids);
        }
      } else if (auto* answer = std::get_if<holder::WorkspacePut>(&msg)) {
        if (!m_seq) m_made.insert(answer->id);
        if (auto node = m_puts.extract(answer->req)) node.mapped()(answer->req, answer->id);
      }
    }
    if (broken || m_fd != fd) {
      disconnect();
      // A restarted holder starts a new table; its socket unit takes the connection at once.
      connect();
    }
    if (changed) m_port.changed();
  }

  void WorkspaceWatcher::disconnect() {
    const bool connected = m_fd >= 0;
    if (connected) ::close(m_fd);
    m_fd = -1;
    m_in.clear();
    m_out.clear();
    m_seq.reset();
    m_made.clear();
    if (connected && m_port.disconnected) m_port.disconnected();
    for (auto& [req, done] : std::exchange(m_puts, {})) done(req, std::nullopt);
  }

  std::set<std::uint64_t> WorkspaceWatcher::closeEmpty() {
    std::set<std::uint64_t> kept;
    std::vector<std::uint64_t> empty;
    for (const holder::WorkspaceInfo& w : m_table.workspaces) {
      if (m_made.contains(w.id)) continue;
      const bool used = std::ranges::any_of(m_table.sessions, [&](const holder::SessionInfo& s) { return s.workspace == w.id; });
      if (used) kept.insert(w.id);
      else empty.push_back(w.id);
    }
    for (const std::uint64_t id : empty) close(id);
    return kept;
  }

} // namespace term
