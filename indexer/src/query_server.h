#pragma once

#include "index_db.h"
#include "live_index.h"
#include "passage.h"
#include "protocols/ipc_channel.h"

#include <poll.h>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace andromeda::index {

  // Answers name queries on a Unix stream socket, one line per request:
  //   query <limit> <text>\n
  //   within <limit> <absolute folder>\t<text>\n the same below one folder; the one row "unindexed" when the index holds
  //     nothing below that folder.
  //   newest <limit> <absolute folder>\n lists its visible files by descending mtime.
  // A word kind:<folder|repo|pdf|image|video|audio|doc|sheet|slides> in text keeps rows of that kind; with no other
  // words the answer is the newest entries of that kind. An unknown kind gets the empty line only.
  // Each answer is one row per line, "path\tmtime_ns\tsize\tkind\tmatch" (kind f file, d folder, r repo folder;
  // match n = name, c = text inside the file, searched from 4 characters), and ends with an empty line.
  //   passage <words>\t<absolute path>\n
  // answers with the line of the file that has the words (see passage.h), then the empty line; only the empty line when
  // there is none or the text of the file is not in the index. It may take as long as a PDF takes to read, and the requests after it on the same connection wait.
  //   load\n
  // loads the names a search needs, for a query that comes soon, and keeps them as long as one does; the empty line only.
  // An unknown request gets the empty line only. Limit is clamped to 1..kMaxLimit.
  class QueryServer {
  public:
    static constexpr int kMaxLimit = 100;

    // Takes ownership of listenFd, a listening socket.
    QueryServer(const IndexDb& db, const LiveIndex& live, int listenFd);
    ~QueryServer();
    QueryServer(const QueryServer&) = delete;
    QueryServer& operator=(const QueryServer&) = delete;

    // Appends the fds to poll: the listening socket, then the clients.
    void addPollFds(std::vector<pollfd>& fds) const;
    // Handles the entries addPollFds() appended, after poll() returned; true when it answered a request.
    bool handle(std::span<const pollfd> fds);

    // The socket systemd passed (socket activation), else a new one bound at path; -1 on error.
    static int listenSocket(const std::filesystem::path& path);
    // The answer to one request line, final empty line included. Each row is compared with the disk first: one that is
    // gone is left out, and one that changed has its present time and size and counts by its name only.
    [[nodiscard]] std::string answer(std::string_view line);
    // The paths where the answers so far found the index out of date, for LiveIndex::recheck().
    [[nodiscard]] std::vector<std::string> takeStale() { return std::exchange(m_stale, {}); }

  private:
    enum class Row : std::uint8_t { Current, Changed, Gone };
    // Compares a row with what is at its path now and gives it the present time and size.
    Row check(FileRow& row, const DiskState& now);
    // The first `wanted` rows of search(limit) of that kind that are still there and, for a match by text, unchanged.
    // Searches again for more when some are not.
    template <typename Search>
    std::vector<FileRow> present(int limit, std::size_t wanted, FileKind kind, bool byText, Search search);
    std::vector<FileRow> newestFiles(std::string_view folder, std::size_t limit);
    void accept();
    // Reads what the client sent and answers each full line; false when the client is gone or misbehaves.
    bool serve(int fd);
    void sendPassages();
    // Hands a passage request for an indexed file to the reader; false when the line is not one.
    bool askPassage(int fd, std::string_view line);

    struct Client {
      ipc::Fd conn;
      ipc::LineReader reader;
      ipc::ClientSlots::Slot slot;
      LatestRequest::Ticket waiting; // for its passage; the default = none
    };

    const IndexDb& m_db;
    const LiveIndex& m_live;
    std::vector<std::string> m_stale;
    int m_listen = -1;
    bool m_answered = false; // since handle() started
    ipc::ClientSlots m_slots{32};
    std::unordered_map<int, Client> m_clients; // by conn fd
    LatestRequest m_tickets; // one series for all clients: a new client can get the fd of one that hung up
    PassageReader m_passages;
  };

} // namespace andromeda::index
