#pragma once

#include "protocols/ipc_channel.h"
#include "protocols/latest_request.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace andromeda::index {

  // The line of `text` that has the most of `words`, the first such line, cut to about kMaxPassage bytes around its
  // first match, on one line. Words match as in the content index: whole and without case or accents, the last one
  // as a prefix. Empty when no line has any.
  inline constexpr std::size_t kMaxPassage = 200;
  [[nodiscard]] std::string passage(std::string_view text, std::string_view words);

  // Reads files again for their passage: the content index keeps no text. One thread, so a slow PDF never holds up
  // the queries.
  class PassageReader {
  public:
    struct Answer {
      LatestRequest::Ticket ticket;
      std::string text;
    };

    PassageReader();
    ~PassageReader();
    PassageReader(const PassageReader&) = delete;
    PassageReader& operator=(const PassageReader&) = delete;

    void ask(LatestRequest::Ticket ticket, std::string path, std::string words);
    // Readable when answers wait.
    [[nodiscard]] int fd() const { return m_ready.get(); }
    [[nodiscard]] std::vector<Answer> take();

  private:
    struct Request {
      LatestRequest::Ticket ticket;
      std::string path;
      std::string words;
    };

    void run();

    ipc::Fd m_ready;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<Request> m_requests;
    std::vector<Answer> m_answers;
    bool m_stop = false;
    std::thread m_thread;
  };

} // namespace andromeda::index
