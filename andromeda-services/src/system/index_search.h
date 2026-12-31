#pragma once

#include "core/poll_source.h"
#include "core/timer_manager.h"
#include "system/index_client.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct FileInfo;

// Search This PC (FILES-UI-SPEC §15): name and content queries to the andromeda-index daemon over its socket
// ($XDG_RUNTIME_DIR/andromeda-index.sock, protocol in indexer/src/query_server.h). Answers come in request order;
// each reaches the callback of its request (an empty answer when the daemon is gone or silent).
class IndexSearch final : public PollSource {
public:
  // A request with no answer by then is Unavailable, and its connection is dropped with everything still asked on it.
  static constexpr std::chrono::seconds kAnswerDeadline{3};

  using Rows = std::vector<std::shared_ptr<const FileInfo>>;
  // Unindexed: the index does not hold the asked folder (hidden, a phone, a USB drive).
  enum class Status : std::uint8_t { Answered, Unavailable, Unindexed };
  using Answer = std::function<void(const std::string& text, Rows rows)>;
  using DetailedAnswer = std::function<void(const std::string& text, Status status, Rows rows)>;

  IndexSearch() = default;
  ~IndexSearch() override;
  IndexSearch(const IndexSearch&) = delete;
  IndexSearch& operator=(const IndexSearch&) = delete;

  [[nodiscard]] static bool available(); // the daemon's socket exists
  // Empty text with a kind = the newest entries of that kind.
  void query(const std::string& text, std::string_view kind, Answer done);
  // A typed search: sent kSearchDebounce after the last call, and it supersedes every earlier search, whose
  // answers are then read without a stat and reach no callback.
  void search(const std::string& text, std::string_view kind, Answer done);
  // Same search, retaining the distinction between zero hits and no answer; below `folder` when it is set. Each
  // `owner` (any address, such as a pane's) has its own typed search: it supersedes only that owner's earlier ones.
  void searchWithStatus(const std::string& text, std::string_view kind, DetailedAnswer done, const std::string& folder = {},
                        const void* owner = nullptr);
  // Stop the debounce and immediately ignore already-sent typed searches.
  // Plain query() callers still receive their answers.
  void cancelSearch();

  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  void disconnect();

  struct Asked {
    std::string text;
    DetailedAnswer done;
    Status status = Status::Answered;
    std::uint64_t search; // 0 for query(); else this search's number, superseded once its owner sends a later one
    const void* owner = nullptr;
    std::chrono::steady_clock::time_point due{};
  };
  struct Typed {
    Timer debounce;
    std::uint64_t newest = 0;
  };
  void send(const std::string& text, std::string_view kind, DetailedAnswer done, std::uint64_t search,
            const std::string& folder, const void* owner);
  [[nodiscard]] bool superseded(const Asked& asked) const {
    return asked.search != 0 && asked.search != m_typed.at(asked.owner).newest;
  }
  // Answers are statted on a thread (a cold answer took 15-84 ms) and reach their callbacks in request order.
  struct Hit {
    std::string path;
    bool text = false; // the words are in the file, not in its name
  };
  void answered(Asked asked, std::vector<Hit> hits, Status status = Status::Answered);
  void deliver(std::uint64_t answer, Rows rows);
  // Runs the deadline for the oldest request that still has a caller; none leaves no timer.
  void armDeadline();
  void expire();

  IndexClient m_client;
  Timer m_deadline;
  std::deque<Asked> m_asked; // the unanswered requests, oldest first
  std::map<const void*, Typed> m_typed; // by owner; entries stay, there are few
  std::uint64_t m_searches = 0;         // searches sent
  std::uint64_t m_answers = 0;      // answers read
  std::uint64_t m_delivered = 0;    // answers delivered; the next one to deliver has this number
  std::map<std::uint64_t, Asked> m_statting;
  std::map<std::uint64_t, Rows> m_statted; // statted, waiting for an earlier answer
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
