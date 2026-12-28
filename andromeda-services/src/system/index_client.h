#pragma once

#include "protocols/ipc_channel.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The one client of the andromeda-index query socket ($XDG_RUNTIME_DIR/andromeda-index.sock, protocol in
// indexer/src/query_server.h), for an event loop: one non-blocking connection, answers in request order.
class IndexClient {
public:
  // One answer: its rows, each "path\tmtime_ns\tsize\tkind\tmatch".
  using Answer = std::function<void(std::vector<std::string> rows)>;

  // Empty without XDG_RUNTIME_DIR.
  [[nodiscard]] static std::string socketPath();
  // The daemon accepts a connection (the setup wizard's probe).
  [[nodiscard]] static bool reachable();

  // Queues one query for at most limit rows of words (newlines become spaces), of that kind when kind is set.
  // With `folder` (absolute) only entries below it. False when the daemon cannot be reached.
  bool newestFiles(int limit, std::string_view directory);
  bool query(int limit, std::string_view words, std::string_view kind, std::string_view folder = {});
  // Queues a request to get ready for a query that comes soon: an answer without rows.
  bool load();
  // Queues a request for the line of the file that has the words: an answer of that one row, or none. It holds up the
  // answers after it, so it goes on a client of its own.
  bool passage(std::string_view words, std::string_view path);
  // Queues a request for a page of all files of a kind that are the user's own, and for word of a change to them; the
  // answers are the rows of `every` and `changes` in query_server.h. A wait holds up the answers after it.
  bool every(std::string_view kind, std::int64_t after);
  bool changes(std::string_view kind, std::uint64_t state);
  // A path the line protocol can carry.
  [[nodiscard]] static bool validFolder(std::string_view folder);
  [[nodiscard]] int fd() const { return m_fd.get(); }
  // POLLIN, and POLLOUT while queued bytes wait for space.
  [[nodiscard]] short pollEvents() const;
  // Writes queued bytes, reads, and gives each complete answer to done, oldest first. False when the daemon went
  // away: the client is then closed and the queries without an answer get none.
  bool dispatch(short revents, const Answer& done);
  void close();

private:
  bool request(std::string line);
  bool flush();

  ipc::Fd m_fd;
  std::string m_out;
  ipc::LineReader m_in{kMaxBuffered};
  std::vector<std::string> m_rows; // the answer being read

  static constexpr std::size_t kMaxBuffered = 1024 * 1024;
};
