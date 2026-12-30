// IndexSearch against a stand-in index daemon that accepts and says nothing: every request is answered Unavailable
// after its deadline, a late answer reaches no later question, and no timer runs while nothing is asked.
#include "core/deferred_call.h"
#include "core/files/file_info.h"
#include "core/timer_manager.h"
#include "system/index_search.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using Status = IndexSearch::Status;
using namespace std::chrono_literals;

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "index_search: %s\n", what);
      std::exit(1);
    }
  }

  // Serves on the test's own thread; it says only what answer() is told to.
  class Daemon {
  public:
    explicit Daemon(const fs::path& path) : m_listen(socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)) {
      sockaddr_un addr{};
      addr.sun_family = AF_UNIX;
      std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
      check(bind(m_listen, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0 && listen(m_listen, 4) == 0,
            "no socket");
    }
    void accept() {
      for (int fd = ::accept(m_listen, nullptr, nullptr); fd >= 0; fd = ::accept(m_listen, nullptr, nullptr)) {
        clients.push_back(fd);
      }
    }
    void answer(std::size_t client, const std::string& rows) {
      // A connection the other side left refuses the bytes; that is what a late answer meets.
      (void)send(clients.at(client), rows.data(), rows.size(), MSG_NOSIGNAL);
    }
    // The other side closed this connection (what it sent before is read away).
    bool left(std::size_t client) {
      char buffer[4096];
      ssize_t got = 0;
      while ((got = recv(clients.at(client), buffer, sizeof(buffer), MSG_DONTWAIT)) > 0) {
      }
      return got == 0;
    }
    std::vector<int> clients;

  private:
    int m_listen;
  };

  struct Heard {
    std::string text;
    Status status;
    std::size_t rows;
  };

  void pump(IndexSearch& search, Daemon& daemon) {
    daemon.accept();
    std::vector<pollfd> fds;
    const std::size_t start = search.addPollFds(fds);
    if (!fds.empty() && poll(fds.data(), fds.size(), 0) > 0) {
      search.dispatch(fds, start);
    }
    for (auto& call : DeferredCall::takePending()) {
      call();
    }
  }

  void tickAhead(std::chrono::milliseconds ahead) {
    TimerManager::instance().tickAt(std::chrono::steady_clock::now() + ahead);
  }
} // namespace

int main() {
  const fs::path dir = fs::temp_directory_path() / std::format("index-search-{}", getpid());
  fs::create_directories(dir);
  std::ofstream(dir / "found.txt") << "x";
  setenv("XDG_RUNTIME_DIR", dir.c_str(), 1);
  Daemon daemon(dir / "andromeda-index.sock");

  IndexSearch search;
  std::vector<Heard> heard;
  const auto hear = [&heard](const std::string& text, Status status, const IndexSearch::Rows& rows) {
    heard.push_back({text, status, rows.size()});
  };

  search.searchWithStatus("first", {}, hear);
  search.query("plain", {}, [&heard](const std::string& text, const IndexSearch::Rows& rows) {
    heard.push_back({text, Status::Answered, rows.size()});
  });
  tickAhead(100ms); // the typing debounce
  pump(search, daemon);
  check(daemon.clients.size() == 1, "not asked");
  tickAhead(2s);
  pump(search, daemon);
  check(heard.empty(), "gave up before the deadline");
  tickAhead(4s);
  check(heard.size() == 2, "a silent daemon left a request open");
  check(heard[0].text == "plain" && heard[0].rows == 0, "the plain query got no empty answer");
  check(heard[1].text == "first" && heard[1].status == Status::Unavailable, "the search was not told Unavailable");
  check(daemon.left(0), "the silent connection was kept");
  check(TimerManager::instance().pollTimeoutMs() < 0, "a timer runs with nothing asked");

  search.searchWithStatus("second", {}, hear);
  tickAhead(100ms);
  pump(search, daemon);
  check(daemon.clients.size() == 2, "the next request did not connect again");
  daemon.answer(0, "\n\n"); // the answers to the old questions, late
  pump(search, daemon);
  check(heard.size() == 2, "a late answer was matched to a newer question");
  daemon.answer(1, std::format("{}\t1\t1\tf\tn\n\n", (dir / "found.txt").string()));
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (heard.size() == 2 && std::chrono::steady_clock::now() < deadline) {
    pump(search, daemon);
    std::this_thread::yield();
  }
  check(heard.size() == 3 && heard[2].text == "second" && heard[2].status == Status::Answered && heard[2].rows == 1,
        "the new question did not get its own answer");
  check(TimerManager::instance().pollTimeoutMs() < 0, "a timer runs after the answer");

  search.searchWithStatus("typed away", {}, hear);
  tickAhead(100ms);
  pump(search, daemon);
  search.cancelSearch();
  check(TimerManager::instance().pollTimeoutMs() < 0, "a timer runs for a search nobody waits for");

  fs::remove_all(dir);
  return 0;
}
