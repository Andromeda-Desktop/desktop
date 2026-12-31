#include "query_server.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>

namespace andromeda::index {

  namespace {
    constexpr std::size_t kMaxLine = 4096;
    constexpr std::size_t kContentRows = 3;
    constexpr long kMinTextQuery = 4;
    constexpr std::size_t kPageBytes = 64UL * 1024; // of paths
    constexpr std::string_view kKindPrefix = "kind:";
    constexpr int kFirstPassedFd = 3; // SD_LISTEN_FDS_START
    constexpr std::chrono::seconds kAcceptRest{1};
    constexpr LatestRequest::Ticket kNoTicket{};

    char typeLetter(EntryType type) {
      switch (type) {
        case EntryType::File:
          return 'f';
        case EntryType::Folder:
          return 'd';
        case EntryType::Repo:
          return 'r';
      }
      return 'f';
    }

    void addRow(std::string& out, const FileRow& row, char match) {
      // A path with a tab or a newline cannot be framed in this protocol.
      if (row.path.find_first_of("\t\n") == std::string::npos) {
        out += std::format("{}\t{}\t{}\t{}\t{}\n", row.path, row.mtime, row.size, typeLetter(row.type), match);
      }
    }

    template <typename T> std::optional<T> parseNumber(std::string_view text) {
      T value{};
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
      return error == std::errc{} && end == text.data() + text.size() ? std::optional(value) : std::nullopt;
    }

    int passedSocket() {
      const char* pid = std::getenv("LISTEN_PID");
      const char* count = std::getenv("LISTEN_FDS");
      if (pid == nullptr || count == nullptr || std::atoi(pid) != getpid() || std::atoi(count) < 1) {
        return -1;
      }
      // systemd passes a blocking socket; accept() must not block the loop.
      fcntl(kFirstPassedFd, F_SETFL, fcntl(kFirstPassedFd, F_GETFL) | O_NONBLOCK);
      fcntl(kFirstPassedFd, F_SETFD, FD_CLOEXEC);
      return kFirstPassedFd;
    }
  } // namespace

  QueryServer::QueryServer(const IndexDb& db, const LiveIndex& live, int listenFd) : m_db(db), m_live(live), m_listen(listenFd) {}

  QueryServer::~QueryServer() {
    m_clients.clear();
    if (m_listen >= 0) {
      close(m_listen);
    }
  }

  int QueryServer::listenSocket(const std::filesystem::path& path) {
    if (const int fd = passedSocket(); fd >= 0) {
      return fd;
    }
    return ipc::listenUnix(path.string(), SOCK_STREAM | SOCK_NONBLOCK, 16, 0, ipc::Stale::Replace).release();
  }

  std::optional<std::chrono::steady_clock::time_point> QueryServer::addPollFds(std::vector<pollfd>& fds) {
    if (m_restsUntil && std::chrono::steady_clock::now() >= *m_restsUntil) {
      m_restsUntil.reset();
    }
    // poll() passes over a negative descriptor.
    fds.push_back({.fd = m_restsUntil ? -1 : m_listen, .events = POLLIN, .revents = 0});
    fds.push_back({.fd = m_passages.fd(), .events = POLLIN, .revents = 0});
    for (const auto& [fd, client] : m_clients) {
      // A client that waits for its answer is only watched for hanging up.
      fds.push_back({.fd = fd, .events = client.waits() ? short{0} : short{POLLIN}, .revents = 0});
    }
    return m_restsUntil;
  }

  bool QueryServer::handle(std::span<const pollfd> fds) {
    m_answered = false;
    for (const pollfd& p : fds) {
      if (p.revents == 0) {
        continue;
      }
      if (p.fd == m_listen) {
        accept();
      } else if (p.fd == m_passages.fd()) {
        sendPassages();
      } else if (const auto client = m_clients.find(p.fd); client == m_clients.end()) {
        continue; // dropped while the passages went out
      } else if (client->second.waits() || !serve(p.fd)) {
        drop(p.fd);
      }
    }
    return m_answered;
  }

  void QueryServer::accept() {
    while (true) {
      auto peer = ipc::acceptPeer(m_listen, SOCK_NONBLOCK);
      if (!peer) {
        if (errno == EACCES) {
          continue; // another user, or a peer without a pidfd
        }
        // The connection stays queued, so the socket stays readable.
        if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) {
          m_restsUntil = std::chrono::steady_clock::now() + kAcceptRest;
        }
        return;
      }
      auto slot = m_slots.acquire();
      if (!slot) {
        continue; // the client sees end of file
      }
      const int fd = peer->conn.get();
      m_clients.emplace(fd, Client{.conn = std::move(peer->conn), .reader = ipc::LineReader(kMaxLine), .slot = std::move(*slot), .waiting = {}, .changes = {}});
    }
  }

  bool QueryServer::serve(int fd) {
    ipc::LineReader& reader = m_clients.at(fd).reader;
    // A client that half-closes after its request still gets the answer.
    std::string out;
    const Client& client = m_clients.at(fd);
    do {
      while (!client.waits()) {
        auto line = reader.nextLine();
        if (!line) {
          break;
        }
        if (askChanges(fd, *line)) {
          continue;
        }
        m_answered = true;
        if (!askPassage(fd, *line)) {
          out += answer(*line);
        }
      }
    } while (!client.waits() && reader.readFrom(fd) > 0);
    if (reader.state() == ipc::LineReader::State::TooLong) {
      return false;
    }
    // Answers are at most kMaxLimit rows or kPageBytes and fit the socket buffer; a client that does not read is dropped
    // rather than allowed to block the daemon.
    const bool sent = out.empty() || send(fd, out.data(), out.size(), MSG_NOSIGNAL | MSG_DONTWAIT) == static_cast<ssize_t>(out.size());
    return sent && (client.waits() || reader.state() == ipc::LineReader::State::Reading);
  }

  bool QueryServer::askPassage(int fd, std::string_view line) {
    constexpr std::string_view kPassage = "passage ";
    const std::size_t tab = line.find('\t');
    if (!line.starts_with(kPassage) || tab == std::string_view::npos || !m_db.hasContent(line.substr(tab + 1))) {
      return false;
    }
    std::string path(line.substr(tab + 1));
    if (const auto now = m_live.look(path); now && now->kind != DiskState::Kind::File) {
      m_stale.push_back(std::move(path));
      return false;
    }
    const LatestRequest::Ticket ticket = m_tickets.begin();
    m_clients.at(fd).waiting = ticket;
    m_passages.ask(ticket, std::move(path), std::string(line.substr(kPassage.size(), tab - kPassage.size())));
    return true;
  }

  bool QueryServer::askChanges(int fd, std::string_view line) {
    constexpr std::string_view kChanges = "changes ";
    if (!line.starts_with(kChanges)) {
      return false;
    }
    line.remove_prefix(kChanges.size());
    const std::size_t space = line.find(' ');
    const auto kind = parseKind(line.substr(0, space));
    const auto seen = space != std::string_view::npos ? parseNumber<std::uint64_t>(line.substr(space + 1)) : std::nullopt;
    if (!kind || !seen) {
      return false; // answer() gives the empty line
    }
    m_clients.at(fd).changes = Client::Changes{.kind = *kind, .seen = *seen};
    return true;
  }

  bool QueryServer::tellChanges() {
    m_answered = false;
    std::vector<int> ready;
    for (const auto& [fd, client] : m_clients) {
      if (client.changes && m_db.changes(client.changes->kind) != client.changes->seen) {
        ready.push_back(fd);
      }
    }
    for (const int fd : ready) {
      Client& client = m_clients.at(fd);
      const std::string out = std::format("at {}\n\n", m_db.changes(client.changes->kind));
      client.changes.reset();
      if (send(fd, out.data(), out.size(), MSG_NOSIGNAL | MSG_DONTWAIT) != static_cast<ssize_t>(out.size()) || !serve(fd)) {
        drop(fd);
      }
    }
    return m_answered;
  }

  void QueryServer::drop(int fd) {
    m_clients.erase(fd);
    m_restsUntil.reset(); // its descriptor is free
  }

  std::string QueryServer::answerEvery(std::string_view request) const {
    const std::size_t space = request.find(' ');
    const auto kind = parseKind(request.substr(0, space));
    const auto after = space != std::string_view::npos ? parseNumber<std::int64_t>(request.substr(space + 1)) : std::nullopt;
    if (!kind || !after) {
      return "\n";
    }
    std::string out = std::format("at {}\n", m_db.changes(*kind));
    if (*after == 0) {
      for (const Child& root : m_db.children(0)) {
        out += root.name.contains('\n') ? std::string() : std::format("root {}\n", root.name);
      }
    }
    const FilePage page = m_db.filesOf(*kind, *after, kPageBytes);
    for (const FileRow& row : page.rows) {
      addRow(out, row, 'n');
    }
    out += page.next != 0 ? std::format("more {}\n\n", page.next) : "\n";
    return out;
  }

  void QueryServer::sendPassages() {
    for (const auto& answer : m_passages.take()) {
      const auto it = std::ranges::find_if(m_clients, [&](const auto& c) { return c.second.waiting == answer.ticket; });
      if (it == m_clients.end()) {
        continue; // it hung up
      }
      const int fd = it->first;
      it->second.waiting = kNoTicket;
      const std::string out = answer.text.empty() ? "\n" : answer.text + "\n\n";
      // Then the requests it sent meanwhile.
      if (send(fd, out.data(), out.size(), MSG_NOSIGNAL | MSG_DONTWAIT) != static_cast<ssize_t>(out.size()) || !serve(fd)) {
        drop(fd);
      }
    }
  }

  QueryServer::Row QueryServer::check(FileRow& row, const DiskState& now) {
    const bool file = row.type == EntryType::File;
    if (now.kind != (file ? DiskState::Kind::File : DiskState::Kind::Folder)) {
      if (now.kind != DiskState::Kind::Covered) {
        m_stale.push_back(row.path);
      }
      return Row::Gone;
    }
    if (now.mtime == row.mtime && now.size == row.size) {
      return Row::Current;
    }
    m_stale.push_back(row.path);
    row.mtime = now.mtime;
    row.size = now.size;
    return Row::Changed;
  }

  template <typename Search>
  std::vector<FileRow> QueryServer::present(int limit, std::size_t wanted, FileKind kind, bool byText, Search search) {
    // Thousands of deleted files may match before the index knows: the answer then goes out short.
    constexpr auto kLongest = std::chrono::milliseconds(50);
    const auto until = std::chrono::steady_clock::now() + kLongest;
    for (;; limit *= 2) {
      std::vector<FileRow> rows = search(limit);
      const bool all = rows.size() < static_cast<std::size_t>(limit);
      std::vector<FileRow> out;
      bool refused = false;
      for (std::size_t i = 0; i < rows.size() && out.size() < wanted; ++i) {
        FileRow& row = rows[i];
        if (!kindMatches(fileKind(row.name, row.type), kind)) {
          continue;
        }
        const auto now = m_live.look(row.path);
        const Row state = now ? check(row, *now) : Row::Current;
        if (state == Row::Current || (state == Row::Changed && !byText)) {
          out.push_back(std::move(row));
        } else {
          refused = true;
        }
      }
      if (!refused || all || out.size() == wanted || std::chrono::steady_clock::now() >= until) {
        return out;
      }
    }
  }

  std::vector<FileRow> QueryServer::newestFiles(std::string_view folder, std::size_t limit) {
    const auto open = m_live.openFolder(std::string(folder));
    if (!open) {
      return m_db.newestFiles(folder, static_cast<int>(limit));
    }
    // Any of its files may be the newest by now.
    std::vector<FileRow> rows;
    const auto id = m_db.idOf(folder);
    for (Child& file : id ? m_db.children(*id) : std::vector<Child>{}) {
      if (file.isDir) {
        continue;
      }
      const DiskState now = *open ? stateIn(*open, file.name) : DiskState{};
      if (now.kind != DiskState::Kind::File || now.mtime != file.mtime || now.size != file.size) {
        m_stale.push_back((std::filesystem::path(folder) / file.name).string());
      }
      if (now.kind == DiskState::Kind::File) {
        rows.push_back({.path = {}, .name = std::move(file.name), .mtime = now.mtime, .size = now.size});
      }
    }
    const std::size_t count = std::min(rows.size(), limit);
    std::ranges::partial_sort(rows, rows.begin() + static_cast<std::ptrdiff_t>(count), [](const FileRow& a, const FileRow& b) {
      return a.mtime != b.mtime ? a.mtime > b.mtime : a.name < b.name;
    });
    rows.resize(count);
    for (FileRow& row : rows) {
      row.path = (std::filesystem::path(folder) / row.name).string();
    }
    return rows;
  }

  std::string QueryServer::answer(std::string_view line) {
    if (line == "load") {
      m_db.loadNames();
      return "\n";
    }
    if (constexpr std::string_view kEvery = "every "; line.starts_with(kEvery)) {
      return answerEvery(line.substr(kEvery.size()));
    }
    const bool listing = line.starts_with("newest ");
    const bool scoped = line.starts_with("within ");
    const std::string_view kQuery = listing ? "newest " : scoped ? "within " : "query ";
    if (!line.starts_with(kQuery)) {
      return "\n";
    }
    line.remove_prefix(kQuery.size());
    int limit = 0;
    const auto [rest, error] = std::from_chars(line.data(), line.data() + line.size(), limit);
    if (error != std::errc{} || rest == line.data() + line.size() || *rest != ' ') {
      return "\n";
    }
    auto arg = line.substr(static_cast<std::size_t>(rest - line.data()) + 1);
    std::optional<std::int64_t> underId;
    if (scoped) {
      const std::size_t tab = arg.find('\t');
      if (tab == std::string_view::npos) {
        return "\n";
      }
      underId = m_db.idOf(arg.substr(0, tab));
      arg.remove_prefix(tab + 1);
      // A skipped folder (build output, a linked worktree) has a row and nothing below it, like an empty one.
      if (!underId || !m_db.hasChildren(*underId)) {
        return "unindexed\n\n";
      }
    }
    // A kind:<word> token filters by kind; the other words are the text.
    std::string text;
    FileKind kind = FileKind::Any;
    for (std::string_view words = listing ? std::string_view{} : arg; !words.empty();) {
      const std::string_view word = words.substr(0, words.find(' '));
      words.remove_prefix(std::min(words.size(), word.size() + 1));
      if (word.empty()) {
        continue;
      }
      if (!word.starts_with(kKindPrefix)) {
        text += text.empty() ? "" : " ";
        text += word;
        continue;
      }
      const auto parsed = parseKind(word.substr(kKindPrefix.size()));
      if (!parsed) {
        return "\n";
      }
      kind = *parsed;
    }
    limit = std::clamp(limit, 1, kMaxLimit);
    const auto most = static_cast<std::size_t>(limit);
    std::vector<FileRow> names = listing
        ? newestFiles(arg, most)
        : present(limit, most, kind, false, [&](int count) { return m_db.queryNames(text, count, kind, underId); });
    std::vector<std::string> named;
    named.reserve(names.size());
    for (const FileRow& row : names) {
      named.push_back(row.path);
    }
    // Three letters match words in nearly every document: noise that costs ~8 ms per query.
    const bool searchText = std::ranges::count_if(text, [](char c) { return std::isspace(static_cast<unsigned char>(c)) == 0; })
        >= kMinTextQuery;
    const bool kindHasText = kind != FileKind::Folder && kind != FileKind::Repo && kind != FileKind::Video;
    std::vector<FileRow> content;
    if (searchText && kindHasText) {
      content = present(kind == FileKind::Any ? limit : kMaxLimit, std::max(most - names.size(), std::min(most, kContentRows)), kind,
                        true, [&](int count) { return m_db.queryContent(text, count, named, underId); });
    }
    // Names first; up to kContentRows rows stay free for files that match by their text.
    names.resize(std::min(names.size(), most - std::min(content.size(), kContentRows)));
    std::string out;
    for (const FileRow& row : names) {
      addRow(out, row, 'n');
    }
    for (std::size_t i = 0; names.size() + i < most && i < content.size(); ++i) {
      addRow(out, content[i], 'c');
    }
    out += '\n';
    return out;
  }

} // namespace andromeda::index
