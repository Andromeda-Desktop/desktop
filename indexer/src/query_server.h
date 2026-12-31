#pragma once

#include "index_db.h"
#include "live_index.h"
#include "passage.h"
#include "protocols/ipc_channel.h"

#include <poll.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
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
  //   every <kind> <after>\n
  // lists all files of a kind that are the user's own (IndexDb::filesOf), in pages: ask with 0 first, then with the
  // number of the page's row "more <number>" until one has none. The first row is "at <number>", which stands for the
  // state of these files; with 0 the rows "root <path>" follow, home first, then the drives. Then the files.
  //   changes <kind> <number>\n
  // answers with a row "at <number>" once the state is another than that number: at once, or when files come, go or
  // change. The requests after it on the same connection wait.
  // An unknown request gets the empty line only. Limit is clamped to 1..kMaxLimit.
  class QueryServer {
  public:
    static constexpr int kMaxLimit = 100;

    // Takes ownership of listenFd, a listening socket.
    QueryServer(const IndexDb& db, const LiveIndex& live, int listenFd);
    ~QueryServer();
    QueryServer(const QueryServer&) = delete;
    QueryServer& operator=(const QueryServer&) = delete;

    // Appends the fds to poll: the listening socket, then the clients. A time: poll no longer than until then, as the
    // socket is left out while accept() lacks a descriptor.
    [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> addPollFds(std::vector<pollfd>& fds);
    // Handles the entries addPollFds() appended, after poll() returned; true when it answered a request.
    bool handle(std::span<const pollfd> fds);

    // The socket systemd passed (socket activation), else a new one bound at path; -1 on error.
    static int listenSocket(const std::filesystem::path& path);
    // The answer to one request line, final empty line included. Each row is compared with the disk first: one that is
    // gone is left out, and one that changed has its present time and size and counts by its name only.
    [[nodiscard]] std::string answer(std::string_view line);
    // The paths where the answers so far found the index out of date, for LiveIndex::recheck().
    [[nodiscard]] std::vector<std::string> takeStale() { return std::exchange(m_stale, {}); }
    // Answers the changes requests whose files changed, after the index was written; true when it answered a queued request.
    bool tellChanges();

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
    void drop(int fd);
    // Reads what the client sent and answers each full line; false when the client is gone or misbehaves.
    bool serve(int fd);
    void sendPassages();
    // Hands a passage request for an indexed file to the reader; false when the line is not one.
    bool askPassage(int fd, std::string_view line);
    // Keeps a changes request until tellChanges(); false when the line is not one.
    bool askChanges(int fd, std::string_view line);
    [[nodiscard]] std::string answerEvery(std::string_view request) const;

    struct Client {
      ipc::Fd conn;
      ipc::LineReader reader;
      ipc::ClientSlots::Slot slot;
      LatestRequest::Ticket waiting; // for its passage; the default = none
      struct Changes {
        FileKind kind;
        std::uint64_t seen;
      };
      std::optional<Changes> changes; // it waits for these
      [[nodiscard]] bool waits() const { return waiting != LatestRequest::Ticket{} || changes.has_value(); }
    };

    const IndexDb& m_db;
    const LiveIndex& m_live;
    std::vector<std::string> m_stale;
    int m_listen = -1;
    std::optional<std::chrono::steady_clock::time_point> m_restsUntil;
    bool m_answered = false; // since handle() started
    ipc::ClientSlots m_slots{32};
    std::unordered_map<int, Client> m_clients; // by conn fd
    LatestRequest m_tickets; // one series for all clients: a new client can get the fd of one that hung up
    PassageReader m_passages;
  };

} // namespace andromeda::index
