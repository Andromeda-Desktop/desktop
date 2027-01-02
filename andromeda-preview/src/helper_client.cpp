#include "helper_client.h"

#include "protocols/ipc_channel.h"

#include "core/log.h"
#include "core/process/process.h"
#include "core/sys/secure_wipe.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

#ifndef ANDROMEDA_PREVIEW_HELPER_PATH
#define ANDROMEDA_PREVIEW_HELPER_PATH "/usr/lib/andromeda/andromeda-preview-helper"
#endif

namespace preview {

  namespace {
    constexpr Logger kLog("preview-helper");
    constexpr std::size_t kMsgSize = 24;
    constexpr std::size_t kMaxFds = 4;
    constexpr int kHelperSocketFd = 3;

    std::array<std::uint8_t, kMsgSize> encode(const HelperMsg& m) {
      std::array<std::uint8_t, kMsgSize> out{};
      const std::array<std::uint32_t, 6> words{m.op, m.a, m.b, m.c, m.d, m.e};
      for (std::size_t i = 0; i < words.size(); ++i) {
        for (std::size_t j = 0; j < 4; ++j) {
          out[i * 4 + j] = static_cast<std::uint8_t>(words[i] >> (8 * j));
        }
      }
      return out;
    }

    HelperMsg decode(const std::array<std::uint8_t, kMsgSize>& in) {
      auto w = [&](std::size_t i) {
        return static_cast<std::uint32_t>(in[i * 4]) | (static_cast<std::uint32_t>(in[i * 4 + 1]) << 8)
            | (static_cast<std::uint32_t>(in[i * 4 + 2]) << 16) | (static_cast<std::uint32_t>(in[i * 4 + 3]) << 24);
      };
      return {w(0), w(1), w(2), w(3), w(4), w(5)};
    }
  } // namespace

  std::string helperPath() {
    if (const char* env = std::getenv("ANDROMEDA_PREVIEW_HELPER"); env != nullptr && *env != '\0') {
      return env;
    }
    return ANDROMEDA_PREVIEW_HELPER_PATH;
  }

  SharedFd::SharedFd(int fd) : m_fd(fd) {}

  SharedFd::~SharedFd() {
    if (m_fd >= 0) {
      ::close(m_fd);
    }
  }

  std::shared_ptr<MappedFd> MappedFd::map(int fd) {
    // The helper is untrusted: an unsealed memfd could shrink under the mapping and fault the window process.
    constexpr int kSeals = F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE;
    struct stat st {};
    const int seals = fcntl(fd, F_GET_SEALS);
    if (seals < 0 || (seals & kSeals) != kSeals || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
      ::close(fd);
      return nullptr;
    }
    const auto size = static_cast<std::size_t>(st.st_size);
    void* data = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (data == MAP_FAILED) {
      return nullptr;
    }
    return std::shared_ptr<MappedFd>(new MappedFd(static_cast<const std::uint8_t*>(data), size));
  }

  MappedFd::~MappedFd() { munmap(const_cast<std::uint8_t*>(m_data), m_size); }

  std::unique_ptr<HelperClient> HelperClient::start(HelperKind kind, const std::string& path, std::chrono::seconds timeout) {
    std::array<int, 2> sv{-1, -1};
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv.data()) != 0) {
      kLog.warn("socketpair: {}", std::strerror(errno));
      return nullptr;
    }
    const std::string helper = helperPath();
    const std::string kindArg = kind == HelperKind::Pdf ? "pdf" : kind == HelperKind::Word ? "word" : kind == HelperKind::Sheet ? "sheet" : kind == HelperKind::Media ? "media"
        : kind == HelperKind::MediaSoftware                         ? "media-sw"
        : kind == HelperKind::Font                                  ? "font"
        : kind == HelperKind::Compare                               ? "compare"
        : kind == HelperKind::Copy                                  ? "copy"
                                                                    : "text";
    std::vector<process::EnvOverride> env;
    // GST_DEBUG lets a test see which decoder the helper picked.
    for (const char* name : {"HOME", "XDG_CACHE_HOME", "RUST_BACKTRACE", "GST_DEBUG"}) {
      if (const char* value = std::getenv(name); value != nullptr) {
        env.push_back({.name = name, .value = value});
      }
    }
    const auto child = process::spawn({
        .argv = {helper, kindArg, path},
        .path = helper,
        .fds = {{sv[1], kHelperSocketFd}},
        .inheritEnv = false,
        .env = std::move(env),
    });
    const int spawnError = errno;
    ::close(sv[1]);
    if (!child) {
      kLog.warn("cannot start {}: {}", helper, std::strerror(spawnError));
      ::close(sv[0]);
      return nullptr;
    }
    return std::unique_ptr<HelperClient>(new HelperClient(sv[0], child->pid, timeout));
  }

  HelperClient::~HelperClient() {
    if (m_fd >= 0) {
      ::close(m_fd);
    }
    if (m_pid > 0) {
      // The helper exits on EOF; SIGKILL covers one stuck in a decoder.
      kill(m_pid, SIGKILL);
      waitpid(m_pid, nullptr, 0);
    }
  }

  void HelperClient::request(const HelperMsg& msg, ReplyCallback callback) { request(msg, std::vector<std::uint8_t>{}, std::move(callback)); }

  void HelperClient::request(const HelperMsg& msg, const std::vector<std::uint8_t>& payload, ReplyCallback callback) {
    if (m_fd < 0 || payload.size() > kMaxPayload) {
      callback(HelperReply{});
      return;
    }
    if (m_refused.contains(about(msg))) {
      callback(HelperReply{.msg = {.op = op::Error, .a = kDamaged}, .data = nullptr, .payload = {}, .fds = {}});
      return;
    }
    const auto head = encode(msg);
    std::vector<std::uint8_t> bytes(head.begin(), head.end());
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    const auto sent = send(m_fd, bytes.data(), bytes.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    if ((msg.op == op::Info || msg.op == op::CopyMake) && !payload.empty()) { // they carry a password
      util::secureWipe(bytes.data() + kMsgSize, payload.size());
    }
    const bool kept = m_keeps && isChange(msg);
    queue({.sent = {.msg = msg, .payload = kept ? payload : std::vector<std::uint8_t>{}, .fd = nullptr}, .kept = kept, .callback = std::move(callback)},
          sent == static_cast<ssize_t>(bytes.size()));
  }

  void HelperClient::request(const HelperMsg& msg, int fd, ReplyCallback callback) {
    if (m_fd < 0 || fd < 0) {
      callback(HelperReply{});
      return;
    }
    const auto bytes = encode(msg);
    const std::string_view view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const auto sent = ipc::sendFds(m_fd, view, std::span<const int>(&fd, 1), ipc::Deadline{});
    const bool kept = m_keeps && isChange(msg);
    queue({.sent = {.msg = msg, .payload = {}, .fd = kept ? std::make_shared<SharedFd>(fcntl(fd, F_DUPFD_CLOEXEC, 0)) : nullptr},
           .kept = kept,
           .callback = std::move(callback)},
          sent == static_cast<ssize_t>(bytes.size()));
  }

  void HelperClient::request(const Sent& sent, ReplyCallback callback) {
    if (sent.fd == nullptr) {
      request(sent.msg, sent.payload, std::move(callback));
      return;
    }
    // Opened again, since the helper before left the place it had read up to.
    const SharedFd fd(::open(std::format("/proc/self/fd/{}", sent.fd->get()).c_str(), O_RDONLY | O_CLOEXEC));
    request(sent.msg, fd.get(), std::move(callback));
  }

  bool HelperClient::isChange(const HelperMsg& msg) {
    switch (msg.op) {
    case op::LinkSet:
    case op::LinkRemove:
    case op::OutlineSet:
    case op::AnnotAdd:
    case op::AnnotRemove:
    case op::AnnotPlace:
    case op::AnnotColor:
    case op::AnnotShape:
    case op::AnnotRewrite:
    case op::RemarkAnswer:
    case op::RemarkDone:
    case op::FieldSet:
    case op::FormClear:
    case op::FieldsMake:
    case op::FieldsDrop:
    case op::Undo:
    case op::Redo:
    case op::PagesArrange:
    case op::PagesTurn:
    case op::PagesBlank:
    case op::PagesIn:
    case op::PagesCrop:
    case op::PagesSize:
    case op::PagesNumber:
    case op::PagesWatermark:
    case op::ScanKeep: // waits for ScanGo
    case op::ScanGo:
    case op::BlockOpen: // the block the next BlockWrite is for
    case op::BlockWrite:
    case op::BlockRemove:
    case op::PicturePlace:
    case op::PictureSwap:
    case op::PictureAdd:
    case op::PenChange:
    case op::SheetChange: return true;
    default: return false;
    }
  }

  HelperClient::About HelperClient::about(const HelperMsg& msg) {
    if (msg.op == op::SheetTile) {
      return {msg.op, (msg.a * 0x9E3779B1U) ^ (msg.b * 0x85EBCA77U) ^ (msg.c * 0xC2B2AE3DU)}; // one part of a sheet, not the sheet
    }
    // The top bits of a page to draw are its turn.
    const bool drawn = msg.op == op::Render || msg.op == op::RenderTile;
    return {msg.op, drawn ? msg.a & ((1U << kTurnShift) - 1) : msg.a};
  }

  std::vector<HelperClient::Sent> HelperClient::takeChanges() { return std::exchange(m_changes, {}); }

  void HelperClient::queue(Pending pending, bool sent) {
    const bool idle = m_pending.empty();
    m_pending.push_back(std::move(pending));
    if (!sent) {
      fail(!idle);
    } else if (idle) {
      startDeadline();
    }
  }

  void HelperClient::startDeadline() {
    const std::uint32_t at = m_pending.empty() ? 0 : m_pending.front().sent.msg.op;
    const bool writes = at == op::Save || at == op::PagesOut || at == op::SealOut;
    m_deadline = std::chrono::steady_clock::now() + (writes ? std::max<std::chrono::seconds>(m_timeout, kSaveTimeout) : m_timeout);
  }

  void HelperClient::notify(const HelperMsg& msg) {
    const auto bytes = encode(msg);
    // No fail() here: it runs the pending callbacks inside the caller. A dead helper shows up as a hangup in dispatch.
    if (m_fd >= 0) {
      (void)send(m_fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
    }
  }

  void HelperClient::readOne() {
    std::array<std::uint8_t, kMsgSize + kMaxPayload> bytes{};
    // Non-blocking: a stale readiness report (the old helper's fd number reused by a new one) must not stall the loop.
    ipc::Received received = ipc::recvFds(m_fd, std::as_writable_bytes(std::span(bytes)), kMaxFds);
    if (received.kind == ipc::Received::Kind::WouldBlock) {
      return;
    }
    if (received.kind != ipc::Received::Kind::Data || received.size < kMsgSize) {
      fail();
      return;
    }
    const auto got = static_cast<std::ptrdiff_t>(received.size);
    std::vector<std::shared_ptr<SharedFd>> fds;
    for (ipc::Fd& fd : received.fds) {
      fds.push_back(std::make_shared<SharedFd>(fd.release()));
    }
    std::array<std::uint8_t, kMsgSize> head{};
    std::memcpy(head.data(), bytes.data(), kMsgSize);
    HelperReply reply{.msg = decode(head), .data = nullptr, .payload = {}, .fds = {}};
    if (reply.msg.op == op::Error) {
      reply.payload.assign(bytes.begin() + kMsgSize, bytes.begin() + got);
    } else if (reply.msg.op == op::FrameReply) {
      reply.payload.assign(bytes.begin() + kMsgSize, bytes.begin() + got);
      reply.fds = std::move(fds);
    } else if (fds.size() == 1) {
      reply.data = MappedFd::map(::dup(fds.front()->get()));
      if (reply.data == nullptr) {
        reply.msg = HelperMsg{};
      }
    }
    if (m_pending.empty()) {
      fail();
      return;
    }
    Pending answered = std::move(m_pending.front());
    m_pending.pop_front();
    startDeadline();
    if (answered.kept && reply.ok()) {
      m_changes.push_back(std::move(answered.sent));
    }
    answered.callback(reply);
  }

  void HelperClient::fail(bool answering) {
    if (m_fd >= 0) {
      ::close(m_fd);
      m_fd = -1;
    }
    if (m_pid > 0) {
      kill(m_pid, SIGKILL);
      waitpid(m_pid, nullptr, 0);
      m_pid = -1;
    }
    auto pending = std::move(m_pending);
    m_pending.clear();
    for (Pending& one : pending) {
      if (one.kept) {
        m_changes.push_back(std::move(one.sent));
      }
    }
    if (const auto lost = std::exchange(m_lost, nullptr)) {
      lost(answering && !pending.empty() ? pending.front().sent.msg : HelperMsg{});
    }
    for (Pending& one : pending) {
      one.callback(HelperReply{});
    }
  }

  void HelperClient::drain() {
    while (m_fd >= 0 && !m_pending.empty()) {
      pollfd pfd{.fd = m_fd, .events = POLLIN, .revents = 0};
      const int timeout = pollTimeoutMs();
      if (timeout == 0) {
        kLog.warn("helper request timed out");
        fail();
        return;
      }
      if (poll(&pfd, 1, timeout) < 0 && errno != EINTR) {
        fail();
        return;
      }
      if ((pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
        readOne();
      }
    }
  }

  void HelperClient::doAddPollFds(std::vector<pollfd>& fds) {
    if (m_fd >= 0 && !m_pending.empty()) {
      fds.push_back({.fd = m_fd, .events = POLLIN, .revents = 0});
    }
  }

  int HelperClient::pollTimeoutMs() const {
    if (m_fd < 0 || m_pending.empty()) {
      return -1;
    }
    const auto left =
        std::chrono::ceil<std::chrono::milliseconds>(m_deadline - std::chrono::steady_clock::now()).count();
    return static_cast<int>(std::max<std::int64_t>(0, left));
  }

  void HelperClient::dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) {
    if (pollTimeoutMs() == 0) {
      kLog.warn("helper request timed out");
      fail();
      return;
    }
    if (startIdx >= fds.size() || fds[startIdx].fd != m_fd) {
      return;
    }
    if ((fds[startIdx].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
      readOne();
    }
  }

} // namespace preview
